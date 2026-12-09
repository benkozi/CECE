// SPDX-License-Identifier: Apache-2.0
//
// Preparing only the part of a rectilinear source grid a destination block can
// touch (ufs-community/CECE#202). Every rank used to prepare the whole source
// for each plan it built: a mesh of all its cells for a conservative plan, a
// sample for each center for a nearest-neighbor plan; at 0.1 degree that is
// 6.48 million cells and about a gibibyte of working memory per build.
//
// Two suites hold the contract:
//  - SourceWindowMeshTest: the description of a rectilinear source by its axes,
//    that the cells made from it are those of the whole grid's mesh number for
//    number, which cells a destination can touch, and how a box that was too
//    small is recognised.
//  - WindowRegridEqualsGlobalTest: a plan build_regrid_plan generates from the
//    box is the plan it generates from the whole grid.

#include <amio/amio.h>
#include <gtest/gtest.h>
#include <mpi.h>
#include <netcdf.h>
#include <unistd.h>

#include <Kokkos_Core.hpp>
#include <algorithm>
#include <axis/topology/mesh_builder.hpp>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

#include "cece/cece_grid_geometry.hpp"
#include "cece/cece_regridder_utils.hpp"
#include "cece/cece_source_window.hpp"

extern "C" void amio_set_parent_communicator(MPI_Fint comm);

namespace {

using cece::io::GeometrySettings;
using cece::io::GridGeometry;
using cece::io::ReconstructionModel;
using cece::io::RectilinearSource;
using cece::io::RegridPlan;
using cece::io::SourceCellBox;
using Mesh = axis::topology::UnstructuredMesh<Kokkos::HostSpace>;

// ---------------------------------------------------------------------------
// Source grids as load_grid_geometry returns them for a file with 1-D centers.
// ---------------------------------------------------------------------------

/// nx x ny centers: longitudes from `lon0` in steps of `dlon`, latitudes from `lat0` in steps of `dlat`.
GridGeometry centers(int nx, int ny, double lon0, double dlon, double lat0, double dlat) {
    GridGeometry geometry;
    geometry.nx = nx;
    geometry.ny = ny;
    for (int i = 0; i < nx; ++i) geometry.center_lon.push_back(lon0 + dlon * i);
    for (int j = 0; j < ny; ++j) geometry.center_lat.push_back(lat0 + dlat * j);
    geometry.provenance = "lon;lat";
    return geometry;
}

/// One degree, 0.5 .. 359.5 E and 89.5 S .. 89.5 N.
GridGeometry one_degree() {
    return centers(360, 180, 0.5, 1.0, -89.5, 1.0);
}

GeometrySettings midpoint() {
    GeometrySettings settings;
    settings.reconstruction = ReconstructionModel::RectilinearMidpoint;
    return settings;
}

bool has_column(const SourceCellBox& box, int column) {
    return std::find(box.columns.begin(), box.columns.end(), column) != box.columns.end();
}

/// A mesh of quadrilateral cells in degrees, each given by its four corners (lon, lat) in order.
Mesh quads(const std::vector<std::vector<std::pair<double, double>>>& cells) {
    std::size_t node_count = 0;
    for (const auto& cell : cells) node_count += cell.size();
    Kokkos::View<double**, Kokkos::LayoutLeft, Kokkos::HostSpace> nodes("test_nodes", node_count, 2);
    Kokkos::View<axis::index_t*, Kokkos::HostSpace> offsets("test_offsets", cells.size() + 1), indices("test_indices", node_count);
    std::size_t node = 0;
    for (std::size_t c = 0; c < cells.size(); ++c) {
        offsets(c) = static_cast<axis::index_t>(node);
        for (const auto& [lon, lat] : cells[c]) {
            nodes(node, 0) = lon;
            nodes(node, 1) = lat;
            indices(node) = static_cast<axis::index_t>(node);
            ++node;
        }
    }
    offsets(cells.size()) = static_cast<axis::index_t>(node);
    return axis::topology::make_unstructured(nodes, offsets, indices, axis::topology::CoordinateSystem::SphericalDeg);
}

/// One cell bounded by two meridians and two latitudes.
Mesh lon_lat_cell(double west, double east, double south, double north) {
    return quads({{{west, south}, {east, south}, {east, north}, {west, north}}});
}

// ---------------------------------------------------------------------------
// A rectilinear inventory in a file, and host blocks, for build_regrid_plan.
// ---------------------------------------------------------------------------

/// A file with 1-D `lon`/`lat` centers (doubles, no bounds) and `emis(time, lat, lon)`.
std::filesystem::path write_inventory(const GridGeometry& grid, const std::string& tag) {
    const auto path = std::filesystem::temp_directory_path() / ("cece_source_window_" + tag + "_" + std::to_string(getpid()) + ".nc");
    int file_id = -1;
    bool ok = nc_create(path.c_str(), NC_CLOBBER | NC_NETCDF4, &file_id) == NC_NOERR;
    int time_dim = -1, lon_dim = -1, lat_dim = -1, lon_var = -1, lat_var = -1, emis_var = -1;
    if (ok)
        ok = nc_def_dim(file_id, "time", NC_UNLIMITED, &time_dim) == NC_NOERR &&
             nc_def_dim(file_id, "lat", static_cast<std::size_t>(grid.ny), &lat_dim) == NC_NOERR &&
             nc_def_dim(file_id, "lon", static_cast<std::size_t>(grid.nx), &lon_dim) == NC_NOERR;
    if (ok) {
        const int emis_dims[3] = {time_dim, lat_dim, lon_dim};
        ok = nc_def_var(file_id, "lon", NC_DOUBLE, 1, &lon_dim, &lon_var) == NC_NOERR &&
             nc_def_var(file_id, "lat", NC_DOUBLE, 1, &lat_dim, &lat_var) == NC_NOERR &&
             nc_def_var(file_id, "emis", NC_FLOAT, 3, emis_dims, &emis_var) == NC_NOERR &&
             nc_put_att_text(file_id, lon_var, "units", sizeof("degrees_east") - 1, "degrees_east") == NC_NOERR &&
             nc_put_att_text(file_id, lat_var, "units", sizeof("degrees_north") - 1, "degrees_north") == NC_NOERR && nc_enddef(file_id) == NC_NOERR;
    }
    if (ok) {
        std::vector<float> emis(static_cast<std::size_t>(grid.nx) * grid.ny, 1.0f);
        const std::size_t start[3] = {0, 0, 0};
        const std::size_t count[3] = {1, static_cast<std::size_t>(grid.ny), static_cast<std::size_t>(grid.nx)};
        ok = nc_put_var_double(file_id, lon_var, grid.center_lon.data()) == NC_NOERR &&
             nc_put_var_double(file_id, lat_var, grid.center_lat.data()) == NC_NOERR &&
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
    GridGeometry grid;
    std::filesystem::path path;
    amio_core_handle core{nullptr};
    amio_dataset_handle dataset{nullptr};

    Inventory(const GridGeometry& source_grid, const std::string& tag) : grid(source_grid), path(write_inventory(source_grid, tag)) {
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

/// A host block with its true corners, as the weather-model coupling gives CECE one.
struct Block {
    std::string name;
    int nx = 0;
    int ny = 0;
    std::vector<double> lon, lat;                ///< centers, nx * ny
    std::vector<double> corner_lon, corner_lat;  ///< (nx + 1) * (ny + 1)
};

/// A block of nx x ny cells of `step` degrees whose lower-left corner is (west, south).
Block lon_lat_block(const std::string& name, int nx, int ny, double west, double south, double step) {
    Block block{name, nx, ny, {}, {}, {}, {}};
    for (int j = 0; j < ny; ++j)
        for (int i = 0; i < nx; ++i) {
            block.lon.push_back(west + step * (i + 0.5));
            block.lat.push_back(south + step * (j + 0.5));
        }
    for (int j = 0; j <= ny; ++j)
        for (int i = 0; i <= nx; ++i) {
            block.corner_lon.push_back(west + step * i);
            block.corner_lat.push_back(south + step * j);
        }
    return block;
}

/// A block of nx x ny general quadrilaterals, as a cubed-sphere tile's are: the lattice of
/// lon_lat_block sheared, so that no two corners share a longitude or a latitude.
Block sheared_block(const std::string& name, int nx, int ny, double west, double south, double step) {
    Block block{name, nx, ny, {}, {}, {}, {}};
    const auto corner_lon = [&](int i, int j) { return west + step * i + 0.21 * step * j; };
    const auto corner_lat = [&](int i, int j) { return south + step * j + 0.13 * step * i; };
    for (int j = 0; j < ny; ++j)
        for (int i = 0; i < nx; ++i) {
            block.lon.push_back(0.25 * (corner_lon(i, j) + corner_lon(i + 1, j) + corner_lon(i + 1, j + 1) + corner_lon(i, j + 1)));
            block.lat.push_back(0.25 * (corner_lat(i, j) + corner_lat(i + 1, j) + corner_lat(i + 1, j + 1) + corner_lat(i, j + 1)));
        }
    for (int j = 0; j <= ny; ++j)
        for (int i = 0; i <= nx; ++i) {
            block.corner_lon.push_back(corner_lon(i, j));
            block.corner_lat.push_back(corner_lat(i, j));
        }
    return block;
}

/// A block of n x n cells centered on the north pole: a square of half-width `reach` degrees on the
/// plane tangent at the pole, turned by `turn` degrees. With n even the pole is a corner of the
/// four middle cells.
Block polar_block(const std::string& name, int n, double reach, double turn) {
    Block block{name, n, n, {}, {}, {}, {}};
    const auto to_lon_lat = [turn](double x, double y, double& lon, double& lat) {
        lat = 90.0 - std::sqrt(x * x + y * y);
        lon = (x == 0.0 && y == 0.0) ? 0.0 : std::atan2(y, x) * 180.0 / std::numbers::pi + turn;
    };
    const double step = 2.0 * reach / n;
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            double lon = 0.0, lat = 0.0;
            to_lon_lat(-reach + step * (i + 0.5), -reach + step * (j + 0.5), lon, lat);
            block.lon.push_back(lon);
            block.lat.push_back(lat);
        }
    for (int j = 0; j <= n; ++j)
        for (int i = 0; i <= n; ++i) {
            double lon = 0.0, lat = 0.0;
            to_lon_lat(-reach + step * i, -reach + step * j, lon, lat);
            block.corner_lon.push_back(lon);
            block.corner_lat.push_back(lat);
        }
    return block;
}

/// build_regrid_plan as the driver calls it for a host block, from the block's part of the source or from the whole.
bool build(const Inventory& inventory, const Block& block, const std::string& method, bool cut, RegridPlan& plan) {
    cece::io::RegridBuildOptions options;
    options.cut_source_to_block = cut;
    return cece::io::build_regrid_plan(inventory.dataset, block.nx, block.ny, block.lon, block.lat, method, 0, block.ny, "", "", plan, midpoint(), {},
                                       &block.corner_lon, &block.corner_lat, nullptr, options);
}

/// |a - b| relative to the larger of them (0 when both are 0).
double relative_difference(double a, double b) {
    const double scale = std::max(std::abs(a), std::abs(b));
    return scale == 0.0 ? 0.0 : std::abs(a - b) / scale;
}

/// Whether two results of the same computation agree to rounding: the source cells' corners are
/// the same numbers either way, but AXIS may take them from another expression for a whole grid.
bool same_to_rounding(double a, double b) {
    return std::abs(a - b) <= 1e-12 + 1e-9 * std::max(std::abs(a), std::abs(b));
}

}  // namespace

// ===========================================================================
// SourceWindowMeshTest
// ===========================================================================

TEST(SourceWindowMeshTest, ADescriptionIsGivenForARectilinearSourceOnly) {
    // A global grid with a declared midpoint reconstruction: axes and cells.
    const auto with_cells = cece::io::rectilinear_source(one_degree(), midpoint());
    ASSERT_TRUE(with_cells.has_value());
    EXPECT_EQ(with_cells->nx, 360);
    EXPECT_EQ(with_cells->ny, 180);
    EXPECT_TRUE(with_cells->has_cells);
    EXPECT_TRUE(with_cells->closes_the_circle);
    for (const auto& values : with_cells->corner_lon) EXPECT_EQ(values.size(), 361u);
    for (const auto& values : with_cells->corner_lat) EXPECT_EQ(values.size(), 181u);
    EXPECT_EQ(with_cells->metadata.provenance, axis::topology::GeometryProvenance::DeclaredGridModel);
    EXPECT_EQ(with_cells->metadata.boundary_model, axis::topology::BoundaryModel::ConstantLatitude);
    EXPECT_EQ(with_cells->metadata.area_model, axis::topology::AreaModel::ConstantLatitudeStrip);

    // The same centers with no reconstruction: axes only, enough for nearest neighbor.
    const auto centers_only = cece::io::rectilinear_source(one_degree(), GeometrySettings{});
    ASSERT_TRUE(centers_only.has_value());
    EXPECT_FALSE(centers_only->has_cells);
    EXPECT_TRUE(centers_only->closes_the_circle);

    // A regional grid does not close the circle.
    const auto regional = cece::io::rectilinear_source(centers(50, 40, 100.5, 1.0, 0.5, 1.0), midpoint());
    ASSERT_TRUE(regional.has_value());
    EXPECT_FALSE(regional->closes_the_circle);

    // Latitudes from north to south are an axis as well.
    EXPECT_TRUE(cece::io::rectilinear_source(centers(360, 180, 0.5, 1.0, 89.5, -1.0), midpoint()).has_value());

    // No description: such a source is prepared whole, as before.
    {
        GridGeometry curvilinear = one_degree();
        curvilinear.centers_curvilinear = true;
        EXPECT_FALSE(cece::io::rectilinear_source(curvilinear, midpoint()).has_value());
    }
    {
        GridGeometry masked = one_degree();
        masked.mask.assign(360 * 180, 1);
        EXPECT_FALSE(cece::io::rectilinear_source(masked, midpoint()).has_value());
    }
    {
        GridGeometry with_bounds = one_degree();
        with_bounds.corner_lon.assign(720, 0.0);
        with_bounds.corner_lat.assign(360, 0.0);
        with_bounds.has_explicit_bounds = true;
        with_bounds.has_cell_geometry = true;
        EXPECT_FALSE(cece::io::rectilinear_source(with_bounds, midpoint()).has_value());
    }
    {
        GeometrySettings gridspec = midpoint();
        gridspec.gridspec_file = "grid.nc";
        EXPECT_FALSE(cece::io::rectilinear_source(one_degree(), gridspec).has_value());
    }
    {
        GeometrySettings other = midpoint();
        other.reconstruction = ReconstructionModel::CurvilinearApproximate;
        EXPECT_FALSE(cece::io::rectilinear_source(one_degree(), other).has_value());
    }
    {
        GridGeometry westward = centers(360, 180, 359.5, -1.0, -89.5, 1.0);
        EXPECT_FALSE(cece::io::rectilinear_source(westward, midpoint()).has_value());
    }
    {
        GridGeometry not_finite = one_degree();
        not_finite.center_lat[7] = std::nan("");
        EXPECT_FALSE(cece::io::rectilinear_source(not_finite, midpoint()).has_value());
    }
    {
        GridGeometry repeated = one_degree();
        repeated.center_lon[11] = repeated.center_lon[10];
        EXPECT_FALSE(cece::io::rectilinear_source(repeated, midpoint()).has_value());
    }
}

// Every cell made from the description is the cell of the whole grid's mesh: the same four
// corners and the same area, bit for bit, whatever the grid's layout.
TEST(SourceWindowMeshTest, TheCellsAreThoseOfTheWholeGridsMesh) {
    struct Case {
        std::string name;
        GridGeometry grid;
        GeometrySettings settings;
    };
    std::vector<Case> cases;
    cases.push_back({"0..360", centers(72, 36, 2.5, 5.0, -87.5, 5.0), midpoint()});
    cases.push_back({"-180..180", centers(72, 36, -177.5, 5.0, -87.5, 5.0), midpoint()});
    cases.push_back({"north to south", centers(72, 36, 2.5, 5.0, 87.5, -5.0), midpoint()});
    cases.push_back({"rows on the poles", centers(72, 37, 0.0, 5.0, -90.0, 5.0), midpoint()});
    cases.push_back({"tenth of a degree steps", centers(90, 45, 0.05, 0.1, 10.05, 0.1), midpoint()});
    {
        Case periodic{"declared periodic", centers(72, 36, 2.5, 5.0, -87.5, 5.0), midpoint()};
        periodic.settings.longitude_periodicity = axis::topology::LongitudePeriodicity{true, 360.0, true};
        cases.push_back(periodic);
    }
    {
        Case uneven{"uneven steps", centers(40, 20, 0.0, 1.0, -30.0, 1.0), midpoint()};
        for (int i = 0; i < 40; ++i) uneven.grid.center_lon[static_cast<std::size_t>(i)] = 3.0 * i + 0.01 * i * i;
        for (int j = 0; j < 20; ++j) uneven.grid.center_lat[static_cast<std::size_t>(j)] = -40.0 + 2.0 * j + 0.03 * j * j;
        cases.push_back(uneven);
    }

    for (const auto& test : cases) {
        SCOPED_TRACE(test.name);
        const auto prepared = cece::io::prepare_grid_geometry(std::make_shared<const GridGeometry>(test.grid), test.settings);
        ASSERT_TRUE(prepared.cells.has_value());
        const Mesh& whole = *prepared.cells;
        const auto source = cece::io::rectilinear_source(test.grid, test.settings);
        ASSERT_TRUE(source.has_value());
        ASSERT_TRUE(source->has_cells);
        const int nx = test.grid.nx, ny = test.grid.ny;

        // The whole grid as a box, and a box of some rows with two runs of columns that include both edges.
        SourceCellBox everything;
        everything.rows = ny;
        for (int i = 0; i < nx; ++i) everything.columns.push_back(i);
        SourceCellBox part;
        part.j0 = 3;
        part.rows = ny - 5;
        for (int i = 0; i < 4; ++i) part.columns.push_back(i);
        for (int i = nx - 6; i < nx; ++i) part.columns.push_back(i);

        for (const SourceCellBox* box : {&everything, &part}) {
            const Mesh cut = cece::io::build_source_box_mesh(*source, *box);
            ASSERT_EQ(cut.n_cells(), box->cells());
            const auto whole_meta = whole.geometry_metadata(), cut_meta = cut.geometry_metadata();
            EXPECT_EQ(cut_meta.provenance, whole_meta.provenance);
            EXPECT_EQ(cut_meta.boundary_model, whole_meta.boundary_model);
            EXPECT_EQ(cut_meta.area_model, whole_meta.area_model);
            EXPECT_EQ(cut_meta.longitude_periodicity.periodic, whole_meta.longitude_periodicity.periodic);
            EXPECT_EQ(cut_meta.longitude_periodicity.period, whole_meta.longitude_periodicity.period);
            ASSERT_EQ(whole.cell_areas().extent(0), static_cast<std::size_t>(nx) * ny);
            ASSERT_EQ(cut.cell_areas().extent(0), box->cells());

            std::size_t different = 0;
            for (int r = 0; r < box->rows && different < 5; ++r) {
                for (std::size_t c = 0; c < box->columns.size() && different < 5; ++c) {
                    const std::size_t local = static_cast<std::size_t>(r) * box->columns.size() + c;
                    const std::size_t global = static_cast<std::size_t>(box->j0 + r) * nx + static_cast<std::size_t>(box->columns[c]);
                    ASSERT_EQ(cut.conn_offsets()(local + 1) - cut.conn_offsets()(local), 4);
                    ASSERT_EQ(whole.conn_offsets()(global + 1) - whole.conn_offsets()(global), 4);
                    bool same = cut.cell_areas()(local) == whole.cell_areas()(global);
                    for (int v = 0; v < 4; ++v) {
                        const auto cut_node = static_cast<std::size_t>(cut.conn_indices()(static_cast<std::size_t>(cut.conn_offsets()(local)) + v));
                        const auto whole_node =
                            static_cast<std::size_t>(whole.conn_indices()(static_cast<std::size_t>(whole.conn_offsets()(global)) + v));
                        same = same && cut.node_coords()(cut_node, 0) == whole.node_coords()(whole_node, 0) &&
                               cut.node_coords()(cut_node, 1) == whole.node_coords()(whole_node, 1);
                    }
                    if (!same) {
                        ++different;
                        ADD_FAILURE() << "cell (" << box->columns[c] << ", " << box->j0 + r << ") differs from the whole grid's";
                    }
                }
            }
        }
    }
}

TEST(SourceWindowMeshTest, ABoxCoversWhatADestinationCellCanOverlap) {
    const auto source = cece::io::rectilinear_source(one_degree(), midpoint());
    ASSERT_TRUE(source.has_value());
    // Row j spans latitudes j - 90 .. j - 89, column i longitudes i .. i + 1.

    // A cell away from the seam and the poles: its rows and columns and two more on each side.
    {
        const SourceCellBox box = cece::io::source_box_for_cells(*source, lon_lat_cell(10.0, 20.0, 30.0, 40.0));
        ASSERT_FALSE(box.empty());
        EXPECT_LE(box.j0, 118);  // rows 120 .. 129 hold the cell
        EXPECT_GE(box.j0, 116);
        EXPECT_GE(box.j0 + box.rows - 1, 131);
        EXPECT_LE(box.j0 + box.rows - 1, 134);
        EXPECT_LE(box.columns.front(), 8);  // columns 10 .. 19 hold it
        EXPECT_GE(box.columns.front(), 6);
        EXPECT_GE(box.columns.back(), 21);
        EXPECT_LE(box.columns.back(), 23);
        EXPECT_EQ(box.columns.size(), static_cast<std::size_t>(box.columns.back() - box.columns.front() + 1));  // one run
        EXPECT_LT(box.cells(), 400u);
    }
    // The same cell given with longitudes a turn away.
    {
        const SourceCellBox box = cece::io::source_box_for_cells(*source, lon_lat_cell(-350.0, -340.0, 30.0, 40.0));
        ASSERT_FALSE(box.empty());
        EXPECT_TRUE(has_column(box, 10));
        EXPECT_TRUE(has_column(box, 19));
        EXPECT_LT(box.columns.size(), 20u);
    }
    // A cell on the seam: two runs of columns, nothing in between.
    {
        const SourceCellBox box = cece::io::source_box_for_cells(*source, lon_lat_cell(-5.0, 5.0, 0.0, 10.0));
        ASSERT_FALSE(box.empty());
        for (int column : {355, 356, 357, 358, 359, 0, 1, 2, 3, 4}) EXPECT_TRUE(has_column(box, column)) << column;
        EXPECT_FALSE(has_column(box, 180));
        EXPECT_FALSE(has_column(box, 20));
        EXPECT_FALSE(has_column(box, 340));
        EXPECT_LE(box.columns.size(), 16u);
        EXPECT_TRUE(std::is_sorted(box.columns.begin(), box.columns.end()));
    }
    // A cell around the north pole: every column, and the rows up to the last.
    {
        const SourceCellBox box = cece::io::source_box_for_cells(*source, quads({{{0.0, 85.0}, {90.0, 85.0}, {180.0, 85.0}, {270.0, 85.0}}}));
        ASSERT_FALSE(box.empty());
        EXPECT_EQ(box.columns.size(), 360u);
        EXPECT_EQ(box.j0 + box.rows, 180);
        EXPECT_LE(box.j0, 173);
        EXPECT_GE(box.j0, 170);
    }
    // A cell with a corner at the pole reaches the polar row, whose cells all meet there.
    {
        const SourceCellBox box = cece::io::source_box_for_cells(*source, quads({{{10.0, 86.0}, {40.0, 86.0}, {25.0, 90.0}, {0.0, 88.0}}}));
        ASSERT_FALSE(box.empty());
        EXPECT_EQ(box.j0 + box.rows, 180);
        EXPECT_EQ(box.columns.size(), 360u);
    }
    // An edge between two points on 60 N a quarter turn apart goes to 67.8 N on the way.
    {
        const SourceCellBox box = cece::io::source_box_for_cells(*source, lon_lat_cell(0.0, 90.0, 50.0, 60.0));
        ASSERT_FALSE(box.empty());
        EXPECT_GE(box.j0 + box.rows - 1, 157);
        EXPECT_LE(box.j0 + box.rows - 1, 161);
    }
    // Several cells: the box holds each one's.
    {
        const Mesh two =
            quads({{{10.0, 30.0}, {12.0, 30.0}, {12.0, 32.0}, {10.0, 32.0}}, {{200.0, -50.0}, {202.0, -50.0}, {202.0, -48.0}, {200.0, -48.0}}});
        const SourceCellBox box = cece::io::source_box_for_cells(*source, two);
        ASSERT_FALSE(box.empty());
        EXPECT_LE(box.j0, 38);
        EXPECT_GE(box.j0 + box.rows - 1, 123);
        EXPECT_TRUE(has_column(box, 10));
        EXPECT_TRUE(has_column(box, 201));
        EXPECT_FALSE(has_column(box, 100));
    }
    // A regional source somewhere else: nothing to overlap.
    {
        const auto regional = cece::io::rectilinear_source(centers(50, 40, 100.5, 1.0, 0.5, 1.0), midpoint());
        ASSERT_TRUE(regional.has_value());
        EXPECT_TRUE(cece::io::source_box_for_cells(*regional, lon_lat_cell(10.0, 20.0, 30.0, 40.0)).empty());
        // And a cell over its edge takes columns up to the edge, with no wrap to the other side.
        const SourceCellBox box = cece::io::source_box_for_cells(*regional, lon_lat_cell(95.0, 103.0, 10.0, 12.0));
        ASSERT_FALSE(box.empty());
        EXPECT_EQ(box.columns.front(), 0);
        EXPECT_LE(box.columns.back(), 6);
    }
}

TEST(SourceWindowMeshTest, ABoxCoversTheCentersNearestToPoints) {
    const auto source = cece::io::rectilinear_source(one_degree(), GeometrySettings{});
    ASSERT_TRUE(source.has_value());
    {
        const std::vector<double> lon{10.2, 14.9}, lat{30.2, 33.7};
        const SourceCellBox box = cece::io::source_box_for_points(*source, lon.data(), lat.data(), lon.size());
        ASSERT_FALSE(box.empty());
        EXPECT_EQ(box.j0, 118);                 // nearest rows 120 and 123
        EXPECT_EQ(box.j0 + box.rows - 1, 125);  // and two more on each side
        EXPECT_EQ(box.columns.front(), 8);      // nearest columns 10 and 14
        EXPECT_EQ(box.columns.back(), 16);
        EXPECT_EQ(box.columns.size(), 9u);
    }
    // A point next to the seam, given either way round: columns on both sides of it.
    for (const double seam_lon : {359.9, -0.1}) {
        const std::vector<double> lon{seam_lon}, lat{0.2};
        const SourceCellBox box = cece::io::source_box_for_points(*source, lon.data(), lat.data(), lon.size());
        ASSERT_FALSE(box.empty());
        for (int column : {358, 359, 0, 1}) EXPECT_TRUE(has_column(box, column)) << column;
        EXPECT_FALSE(has_column(box, 180));
        EXPECT_LE(box.columns.size(), 6u);
    }
    // A point at a pole is as near to every column.
    {
        const std::vector<double> lon{12.0}, lat{90.0};
        const SourceCellBox box = cece::io::source_box_for_points(*source, lon.data(), lat.data(), lon.size());
        ASSERT_FALSE(box.empty());
        EXPECT_EQ(box.columns.size(), 360u);
        EXPECT_EQ(box.j0 + box.rows, 180);
    }
    // A regional source: a point beyond its edge takes the columns at that edge.
    {
        const auto regional = cece::io::rectilinear_source(centers(50, 40, 100.5, 1.0, 0.5, 1.0), GeometrySettings{});
        ASSERT_TRUE(regional.has_value());
        const std::vector<double> lon{98.0}, lat{20.2};
        const SourceCellBox box = cece::io::source_box_for_points(*regional, lon.data(), lat.data(), lon.size());
        ASSERT_FALSE(box.empty());
        EXPECT_EQ(box.columns.front(), 0);
        EXPECT_EQ(box.columns.back(), 2);
    }
}

TEST(SourceWindowMeshTest, AnUnusedRingMeansTheBoxWasLargeEnough) {
    const auto source = cece::io::rectilinear_source(centers(36, 18, 5.0, 10.0, -85.0, 10.0), midpoint());
    ASSERT_TRUE(source.has_value());
    ASSERT_TRUE(source->closes_the_circle);

    // Rows 3 .. 6 and columns 5 .. 8: cell r * 4 + c of the box.
    SourceCellBox box;
    box.j0 = 3;
    box.rows = 4;
    box.columns = {5, 6, 7, 8};
    const auto used = [&](const std::vector<axis::index_t>& cells) {
        return cece::io::source_box_ring_is_unused(*source, box, cells.data(), cells.size());
    };
    EXPECT_TRUE(used({5, 6, 9, 10}));  // the four cells inside the ring
    EXPECT_FALSE(used({5, 1}));        // first row of the box
    EXPECT_FALSE(used({5, 13}));       // last row
    EXPECT_FALSE(used({5, 4}));        // first column
    EXPECT_FALSE(used({5, 7}));        // last column
    EXPECT_FALSE(used({5, 16}));       // not a cell of the box

    // At the grid's own edge there is nothing beyond the box.
    box.j0 = 0;
    EXPECT_TRUE(used({1, 2, 5, 6}));
    EXPECT_FALSE(used({13}));

    // Two runs over the seam of a grid that closes the circle: columns 35 and 0 are neighbors.
    box.j0 = 3;
    box.columns = {0, 1, 34, 35};
    EXPECT_TRUE(used({4, 7}));  // row 1: columns 0 and 35
    EXPECT_FALSE(used({5}));    // column 1, whose neighbor 2 is not in the box
    EXPECT_FALSE(used({6}));    // column 34
    // Every column: no ring in longitude.
    box.columns.clear();
    for (int i = 0; i < 36; ++i) box.columns.push_back(i);
    EXPECT_TRUE(used({36, 71}));  // row 1, first and last column
}

// ===========================================================================
// WindowRegridEqualsGlobalTest
// ===========================================================================

namespace {

struct Comparison {
    double largest_weight_difference = 0.0;
    double largest_field_difference = 0.0;
};

/// A plan generated from the block's part of the source against the plan generated from the whole.
void expect_same_plan(const Inventory& inventory, const Block& block, const std::string& method, bool exact, Comparison& comparison) {
    SCOPED_TRACE(block.name + " " + method);
    const std::size_t whole_cells = static_cast<std::size_t>(inventory.grid.nx) * inventory.grid.ny;
    RegridPlan whole, cut;
    ASSERT_TRUE(build(inventory, block, method, false, whole));
    ASSERT_TRUE(build(inventory, block, method, true, cut));
    ASSERT_TRUE(whole.built);
    ASSERT_TRUE(cut.built);

    // What each was generated from.
    EXPECT_FALSE(whole.source_cut);
    EXPECT_EQ(whole.source_cells_built, whole_cells);
    EXPECT_TRUE(cut.source_cut);
    EXPECT_GT(cut.source_cells_built, 0u);
    EXPECT_LT(cut.source_cells_built, whole_cells);

    // The same window of the source grid, and both relative to it.
    ASSERT_TRUE(whole.window_relative);
    ASSERT_TRUE(cut.window_relative);
    EXPECT_EQ(cut.src_j0, whole.src_j0);
    EXPECT_EQ(cut.src_rows, whole.src_rows);
    EXPECT_EQ(cut.src_i0, whole.src_i0);
    EXPECT_EQ(cut.src_cols, whole.src_cols);
    EXPECT_EQ(cut.file_nx, whole.file_nx);
    EXPECT_EQ(cut.file_ny, whole.file_ny);

    // The same weights at the same places.
    ASSERT_EQ(cut.matrix.n_src(), whole.matrix.n_src());
    ASSERT_EQ(cut.matrix.n_dst(), whole.matrix.n_dst());
    ASSERT_EQ(cut.matrix.nnz(), whole.matrix.nnz());
    ASSERT_GT(cut.matrix.nnz(), 0u);
    ASSERT_TRUE(cut.matrix.is_csr());
    for (std::size_t row = 0; row <= cut.matrix.n_dst(); ++row) ASSERT_EQ(cut.matrix.row_ptr()(row), whole.matrix.row_ptr()(row)) << row;
    for (std::size_t k = 0; k < cut.matrix.nnz(); ++k) {
        ASSERT_EQ(cut.matrix.col_idx()(k), whole.matrix.col_idx()(k)) << k;
        const double a = cut.matrix.csr_values()(k), b = whole.matrix.csr_values()(k);
        comparison.largest_weight_difference = std::max(comparison.largest_weight_difference, relative_difference(a, b));
        if (exact)
            ASSERT_EQ(a, b) << k;
        else
            ASSERT_TRUE(same_to_rounding(a, b)) << k << ": " << a << " and " << b;
    }
    // What the matrix holds per source and destination cell.
    ASSERT_EQ(cut.matrix.frac_a().extent(0), whole.matrix.frac_a().extent(0));
    ASSERT_EQ(cut.matrix.area_a().extent(0), whole.matrix.area_a().extent(0));
    for (std::size_t c = 0; c < cut.matrix.frac_a().extent(0); ++c) {
        ASSERT_NEAR(cut.matrix.frac_a()(c), whole.matrix.frac_a()(c), 1e-9) << c;
    }
    for (std::size_t c = 0; c < cut.matrix.area_a().extent(0); ++c) {
        ASSERT_LE(relative_difference(cut.matrix.area_a()(c), whole.matrix.area_a()(c)), 1e-12) << c;
    }
    ASSERT_EQ(cut.matrix.frac_b().extent(0), whole.matrix.frac_b().extent(0));
    for (std::size_t c = 0; c < cut.matrix.frac_b().extent(0); ++c) {
        ASSERT_NEAR(cut.matrix.frac_b()(c), whole.matrix.frac_b()(c), 1e-9) << c;
    }
    const auto cut_print = cece::io::regrid_plan_fingerprint(cut), whole_print = cece::io::regrid_plan_fingerprint(whole);
    EXPECT_EQ(cut_print.nnz, whole_print.nnz);
    EXPECT_EQ(cut_print.source_cell_sum, whole_print.source_cell_sum);
    EXPECT_LE(relative_difference(cut_print.weight_sum, whole_print.weight_sum), 1e-9);

    // The same field from a record of the window.
    std::vector<double> record(cut.record_cells());
    for (int j = 0; j < cut.record_rows(); ++j)
        for (int i = 0; i < cut.record_cols(); ++i)
            record[static_cast<std::size_t>(j) * cut.record_cols() + i] =
                3.0 + std::sin(0.37 * (cut.record_j0() + j)) * std::cos(0.11 * (cut.record_i0() + i)) + 1e-3 * (cut.record_i0() + i);
    std::vector<double> from_cut, from_whole;
    ASSERT_TRUE(cece::io::apply_regrid_plan_to_record(cut, record.data(), record.size(), block.nx, from_cut));
    ASSERT_TRUE(cece::io::apply_regrid_plan_to_record(whole, record.data(), record.size(), block.nx, from_whole));
    ASSERT_EQ(from_cut.size(), static_cast<std::size_t>(block.nx) * block.ny);
    ASSERT_EQ(from_whole.size(), from_cut.size());
    for (std::size_t k = 0; k < from_cut.size(); ++k) {
        comparison.largest_field_difference = std::max(comparison.largest_field_difference, relative_difference(from_cut[k], from_whole[k]));
        if (exact)
            ASSERT_EQ(from_cut[k], from_whole[k]) << k;
        else
            ASSERT_TRUE(same_to_rounding(from_cut[k], from_whole[k])) << k << ": " << from_cut[k] << " and " << from_whole[k];
    }
}

Block seam_block() {
    return sheared_block("on the seam", 6, 4, -9.3, -6.4, 3.0);
}

/// Host blocks of general quadrilaterals in the places that differ: away from everything, on the
/// source's seam, next to a pole, in the south, and over a pole. Their positions are generic: no
/// edge of a block lies on an edge of a source cell (an overlap of no area would be found or not
/// by rounding) and no center is halfway between two source centers (a tie for the nearest).
std::vector<Block> blocks() {
    return {sheared_block("mid-latitude", 6, 4, 10.3, 20.2, 3.0), seam_block(), sheared_block("near the pole", 5, 3, 100.2, 74.2, 3.9),
            sheared_block("southern", 4, 4, 250.1, -71.3, 2.6), polar_block("over the pole", 8, 14.3, 7.3)};
}

/// What a plan makes of the source's own latitudes: about the latitude of each destination cell.
/// The largest difference from the cell centers, in degrees.
double latitude_error(const RegridPlan& plan, const Inventory& inventory, const Block& block) {
    std::vector<double> record(plan.record_cells());
    for (int j = 0; j < plan.record_rows(); ++j)
        for (int i = 0; i < plan.record_cols(); ++i)
            record[static_cast<std::size_t>(j) * plan.record_cols() + i] = inventory.grid.center_lat[static_cast<std::size_t>(plan.record_j0() + j)];
    std::vector<double> mapped;
    if (!cece::io::apply_regrid_plan_to_record(plan, record.data(), record.size(), block.nx, mapped) || mapped.size() != block.lat.size()) return 1e9;
    double largest = 0.0;
    for (std::size_t k = 0; k < mapped.size(); ++k) largest = std::max(largest, std::abs(mapped[k] - block.lat[k]));
    return largest;
}

}  // namespace

TEST(WindowRegridEqualsGlobalTest, AConservativePlanFromTheBlocksPartOfTheSourceIsThePlanFromTheWhole) {
    const Inventory inventory(one_degree(), "one_degree");
    ASSERT_TRUE(inventory.dataset) << "could not write or open the inventory file";
    Comparison comparison;
    for (const Block& block : blocks()) expect_same_plan(inventory, block, "consd", false, comparison);
    RecordProperty("largest_relative_weight_difference", std::to_string(comparison.largest_weight_difference));
    std::cout << "consd: largest relative difference of a weight " << comparison.largest_weight_difference << ", of a mapped value "
              << comparison.largest_field_difference << std::endl;
}

TEST(WindowRegridEqualsGlobalTest, ANearestNeighborPlanFromTheBlocksPartOfTheSourceIsThePlanFromTheWhole) {
    const Inventory inventory(one_degree(), "one_degree_nn");
    ASSERT_TRUE(inventory.dataset) << "could not write or open the inventory file";
    Comparison comparison;
    for (const Block& block : blocks()) expect_same_plan(inventory, block, "nn", true, comparison);
}

TEST(WindowRegridEqualsGlobalTest, OtherLayoutsOfTheSourceGiveTheSamePlanToo) {
    // Longitudes from 180 W, and rows centered on the poles (whose cells reach past them).
    const Inventory west(centers(360, 180, -179.5, 1.0, -89.5, 1.0), "west");
    const Inventory on_poles(centers(144, 91, 0.0, 2.5, -90.0, 2.0), "on_poles");
    for (const Inventory* inventory : {&west, &on_poles}) {
        ASSERT_TRUE(inventory->dataset) << "could not write or open the inventory file";
        Comparison comparison;
        for (const Block& block : blocks()) {
            expect_same_plan(*inventory, block, "consd", false, comparison);
            expect_same_plan(*inventory, block, "nn", true, comparison);
        }
    }
}

// A plan generated from the block's part of the source puts the source's values where they
// belong: the source's own latitudes come out as the latitudes of the block's cells. This holds
// for a source whose rows go from north to south as well. (For such a source with even spacing
// the comparison with the whole grid is not made: AXIS's regular-lattice shortcut reads the
// whole mesh's rows from south to north, HELM 448a3e8, and what it gives is printed here.)
TEST(WindowRegridEqualsGlobalTest, ThePlanPutsTheSourcesLatitudesWhereTheyBelong) {
    const Inventory northward(one_degree(), "northward");
    const Inventory southward(centers(360, 180, 0.5, 1.0, 89.5, -1.0), "southward");
    for (const Inventory* inventory : {&northward, &southward}) {
        ASSERT_TRUE(inventory->dataset) << "could not write or open the inventory file";
        const bool north_to_south = inventory == &southward;
        for (const Block& block : blocks()) {
            for (const std::string method : {"consd", "nn"}) {
                SCOPED_TRACE(block.name + " " + method + (north_to_south ? " north to south" : " south to north"));
                RegridPlan cut, whole;
                ASSERT_TRUE(build(*inventory, block, method, true, cut));
                EXPECT_TRUE(cut.source_cut);
                // A cell of the block is a few degrees across; its mean latitude is within one of its center's.
                EXPECT_LT(latitude_error(cut, *inventory, block), 1.0);
                ASSERT_TRUE(build(*inventory, block, method, false, whole));
                std::cout << "latitudes mapped by " << method << " to block '" << block.name << "' from a source "
                          << (north_to_south ? "north to south" : "south to north") << ": largest error from the block's part "
                          << latitude_error(cut, *inventory, block) << " deg, from the whole grid " << latitude_error(whole, *inventory, block)
                          << " deg (weights " << cut.matrix.nnz() << " and " << (whole.built ? whole.matrix.nnz() : 0) << ")" << std::endl;
            }
        }
    }
}

// A block whose edges lie on edges of source cells: a tile of a cubed sphere has its edges on
// meridians 90 degrees apart and its middle on the equator, where a 0.1-degree grid has cell
// edges. A destination cell and a source cell that only share such an edge overlap in no area,
// and whether the clipper returns nothing or a weight of rounding size for the pair depends on
// the last bit of the corners' sines and cosines, which AXIS takes from a table for a whole even
// lattice. The two plans may then differ in such weights, and in nothing else.
TEST(WindowRegridEqualsGlobalTest, EdgesOnSourceCellEdgesDifferOnlyByOverlapsOfNoArea) {
    // A tenth of a degree, cell edges on the tenths: 0 .. 60 E and 10 .. 50 N.
    const Inventory inventory(centers(600, 400, 0.05, 0.1, 10.05, 0.1), "tenth");
    ASSERT_TRUE(inventory.dataset) << "could not write or open the inventory file";
    // Columns of cells between meridians on whole degrees; the rows are tilted, so the block is not a lattice.
    Block block{"edges on meridians", 6, 4, {}, {}, {}, {}};
    const auto corner_lon = [](int i) { return 20.0 + 3.0 * i; };
    const auto corner_lat = [](int i, int j) { return 20.2 + 3.0 * j + 0.39 * i; };
    for (int j = 0; j < block.ny; ++j)
        for (int i = 0; i < block.nx; ++i) {
            block.lon.push_back(0.5 * (corner_lon(i) + corner_lon(i + 1)));
            block.lat.push_back(0.25 * (corner_lat(i, j) + corner_lat(i + 1, j) + corner_lat(i + 1, j + 1) + corner_lat(i, j + 1)));
        }
    for (int j = 0; j <= block.ny; ++j)
        for (int i = 0; i <= block.nx; ++i) {
            block.corner_lon.push_back(corner_lon(i));
            block.corner_lat.push_back(corner_lat(i, j));
        }

    RegridPlan whole, cut;
    ASSERT_TRUE(build(inventory, block, "consd", false, whole));
    ASSERT_TRUE(build(inventory, block, "consd", true, cut));
    EXPECT_FALSE(whole.source_cut);
    ASSERT_TRUE(cut.source_cut);
    ASSERT_TRUE(whole.window_relative);
    ASSERT_TRUE(cut.window_relative);

    // The weights of each by destination cell and source cell of the grid.
    const auto weights = [](const RegridPlan& plan) {
        std::map<std::pair<std::size_t, std::size_t>, double> by_cells;
        for (std::size_t row = 0; row < plan.matrix.n_dst(); ++row) {
            for (auto k = static_cast<std::size_t>(plan.matrix.row_ptr()(row)); k < static_cast<std::size_t>(plan.matrix.row_ptr()(row + 1)); ++k) {
                const auto cell = static_cast<std::size_t>(plan.matrix.col_idx()(k));
                const std::size_t grid_cell = (static_cast<std::size_t>(plan.src_j0) + cell / static_cast<std::size_t>(plan.src_cols)) *
                                                  static_cast<std::size_t>(plan.file_nx) +
                                              static_cast<std::size_t>(plan.src_i0) + cell % static_cast<std::size_t>(plan.src_cols);
                by_cells[{row, grid_cell}] += plan.matrix.csr_values()(k);
            }
        }
        return by_cells;
    };
    const auto from_whole = weights(whole), from_cut = weights(cut);
    std::size_t only_whole = 0, only_cut = 0, both = 0;
    double largest_single = 0.0;
    for (const auto& [cells, weight] : from_cut) {
        const auto match = from_whole.find(cells);
        if (match == from_whole.end()) {
            ++only_cut;
            largest_single = std::max(largest_single, std::abs(weight));
            EXPECT_LT(std::abs(weight), 1e-12) << "destination cell " << cells.first << ", source cell " << cells.second;
        } else {
            ++both;
            ASSERT_TRUE(same_to_rounding(weight, match->second))
                << "destination cell " << cells.first << ", source cell " << cells.second << ": " << weight << " and " << match->second;
        }
    }
    for (const auto& [cells, weight] : from_whole) {
        if (from_cut.count(cells) != 0) continue;
        ++only_whole;
        largest_single = std::max(largest_single, std::abs(weight));
        EXPECT_LT(std::abs(weight), 1e-12) << "destination cell " << cells.first << ", source cell " << cells.second;
    }
    EXPECT_GT(both, 10000u);
    std::cout << "edges on source cell edges: " << both << " weights in both plans, " << only_whole << " only from the whole grid, " << only_cut
              << " only from the block's part, the largest of those " << largest_single << std::endl;
    // Every destination cell is covered either way.
    for (std::size_t cell = 0; cell < cut.matrix.frac_b().extent(0); ++cell) {
        EXPECT_NEAR(cut.matrix.frac_b()(cell), 1.0, 1e-9) << cell;
        EXPECT_NEAR(whole.matrix.frac_b()(cell), 1.0, 1e-9) << cell;
    }
}

// The seam block's plan keeps a record of the whole width (one interval of columns that does not
// wrap), but it was generated from the two runs of columns the block touches.
TEST(WindowRegridEqualsGlobalTest, ABlockOnTheSeamIsGeneratedFromTwoRunsOfColumns) {
    const Inventory inventory(one_degree(), "seam");
    ASSERT_TRUE(inventory.dataset) << "could not write or open the inventory file";
    const Block block = seam_block();
    for (const std::string method : {"consd", "nn"}) {
        SCOPED_TRACE(method);
        RegridPlan plan;
        ASSERT_TRUE(build(inventory, block, method, true, plan));
        EXPECT_TRUE(plan.source_cut);
        // Columns from both ends of the grid, so a record nearly or wholly as wide as the grid.
        EXPECT_GT(plan.src_cols, 350);
        // About 20 degrees by 14 with two cells of margin: far fewer cells than the 360 columns of its rows.
        EXPECT_LT(plan.source_cells_built, 700u);
        EXPECT_LT(plan.source_cells_built, static_cast<std::size_t>(plan.src_rows) * 360u / 4u);
        if (method == "consd") {
            EXPECT_EQ(plan.src_cols, 360);
            // Every cell of the block is covered, the ones over the seam included.
            ASSERT_EQ(plan.matrix.frac_b().extent(0), static_cast<std::size_t>(block.nx) * block.ny);
            for (std::size_t cell = 0; cell < plan.matrix.frac_b().extent(0); ++cell) EXPECT_NEAR(plan.matrix.frac_b()(cell), 1.0, 1e-9) << cell;
        }
    }
}

// What cannot be described by its axes is prepared whole, with the result it had.
TEST(WindowRegridEqualsGlobalTest, ASourceOrMethodThatIsNotCutIsPreparedWhole) {
    const Inventory inventory(one_degree(), "not_cut");
    ASSERT_TRUE(inventory.dataset) << "could not write or open the inventory file";
    const Block block = sheared_block("mid-latitude", 6, 4, 10.3, 20.2, 3.0);
    // Bilinear stencils are located on the whole structured source.
    RegridPlan bilinear;
    ASSERT_TRUE(build(inventory, block, "bilinear", true, bilinear));
    EXPECT_TRUE(bilinear.built);
    EXPECT_FALSE(bilinear.source_cut);
    EXPECT_EQ(bilinear.source_cells_built, 360u * 180u);
    // Asked not to cut.
    RegridPlan whole;
    ASSERT_TRUE(build(inventory, block, "consd", false, whole));
    EXPECT_FALSE(whole.source_cut);
    EXPECT_EQ(whole.source_cells_built, 360u * 180u);
    // A block that is itself a latitude-longitude lattice: AXIS overlaps the two lattices as
    // rectangles, which needs the source as one lattice. Its nearest-neighbor plan is cut.
    const Block lattice = lon_lat_block("lattice", 6, 4, 10.3, 20.2, 3.0);
    RegridPlan lattice_conservative, lattice_whole, lattice_nearest;
    ASSERT_TRUE(build(inventory, lattice, "consd", true, lattice_conservative));
    ASSERT_TRUE(build(inventory, lattice, "consd", false, lattice_whole));
    EXPECT_FALSE(lattice_conservative.source_cut);
    ASSERT_EQ(lattice_conservative.matrix.nnz(), lattice_whole.matrix.nnz());
    for (std::size_t k = 0; k < lattice_whole.matrix.nnz(); ++k) {
        ASSERT_EQ(lattice_conservative.matrix.col_idx()(k), lattice_whole.matrix.col_idx()(k)) << k;
        ASSERT_EQ(lattice_conservative.matrix.csr_values()(k), lattice_whole.matrix.csr_values()(k)) << k;
    }
    ASSERT_TRUE(build(inventory, lattice, "nn", true, lattice_nearest));
    EXPECT_TRUE(lattice_nearest.source_cut);
    // The default cuts.
    RegridPlan by_default;
    cece::io::GeometrySettings source = midpoint();
    ASSERT_TRUE(cece::io::build_regrid_plan(inventory.dataset, block.nx, block.ny, block.lon, block.lat, "consd", 0, block.ny, "", "", by_default,
                                            source, {}, &block.corner_lon, &block.corner_lat, nullptr));
    EXPECT_TRUE(by_default.source_cut);
}
