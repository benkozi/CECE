// SPDX-License-Identifier: Apache-2.0
// CECE — Chemical Emissions Coupling Engine
// Copyright (c) HELM Project Contributors

#ifndef CECE_REGRIDDER_UTILS_HPP
#define CECE_REGRIDDER_UTILS_HPP

#include <amio/amio.h>

#include <Kokkos_Core.hpp>
#include <algorithm>
#include <axis/axis.hpp>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "cece/cece_grid_geometry.hpp"
#include "cece/cece_source_window.hpp"

namespace cece::io {

/// Stage 2: resolve documented names to one explicit method configuration.
RegridMethodSettings resolve_regrid_method(const std::string& method_name);

/// Stage 2: validate coordinate shape/range and method prerequisites without
/// constructing meshes or generating weights.
ValidatedRegridRequest validate_regrid_prerequisites(const GridGeometry& source, const GridGeometry& destination,
                                                     const RegridMethodSettings& settings, int j0, int j1,
                                                     RegridBackend backend = RegridBackend::Host);

/// Build an AXIS UnstructuredMesh from rectilinear coordinate arrays or a FV3 NetCDF grid specification file.
/// The band starts at global row `j0` and spans `nband` rows.
axis::topology::UnstructuredMesh<Kokkos::HostSpace> build_axis_mesh(int nx, int nband, int j0, const std::vector<double>& lons,
                                                                    const std::vector<double>& lats, const std::filesystem::path& gridspec_file = "");

/// Convenience overload that builds a whole-grid mesh (band offset `j0 = 0`).
inline axis::topology::UnstructuredMesh<Kokkos::HostSpace> build_axis_mesh(int nx, int ny, const std::vector<double>& lons,
                                                                           const std::vector<double>& lats,
                                                                           const std::filesystem::path& gridspec_file = "") {
    return build_axis_mesh(nx, ny, 0, lons, lats, gridspec_file);
}

/// Build the destination sub-mesh for a rectilinear latitude band [j0, j1) with
/// GLOBALLY-CONSISTENT cell corners. Unlike a plain build_axis_mesh over a
/// band-local coordinate slice (whose outer latitude edges AXIS would extrapolate
/// one-sidedly from band-local centers — correct only on a uniform grid), this
/// derives every latitude edge from the FULL global `full_lats` center array and
/// every longitude edge from the full `full_lons` (periodic), so the band's
/// boundary rows carry the true global cell edges (the midpoint to the neighbour
/// row owned by an adjacent rank). This makes the band conservative regrid match
/// the corresponding rows of the global regrid exactly on non-uniform grids.
/// `full_lons` has length nx (rectilinear); `full_lats` is the full global
/// latitude center array of length >= j1.
axis::topology::UnstructuredMesh<Kokkos::HostSpace> build_band_mesh_with_global_corners(int nx, int j0, int j1, const std::vector<double>& full_lons,
                                                                                        const std::vector<double>& full_lats);

/// Build the destination sub-mesh for a CURVILINEAR latitude band [j0, j1) with
/// GLOBALLY-CONSISTENT 2-D cell corners. The band's boundary corners depend on
/// neighbour centers in both longitude and latitude, so they are derived from the
/// FULL global curvilinear center arrays via the same AXIS shared corner-synthesis
/// kernel used for the rectilinear band (axis::topology::synthesize_band_corners),
/// then pinned with set_corners. This makes the curvilinear band conservative
/// regrid match the corresponding rows of the global regrid at the seams, and
/// leaves a whole-grid (single-rank) band byte-for-byte identical to the global
/// mesh. `full_center_lon`/`full_center_lat` are the flattened global centers
/// (length nx * ny_global, index i + j*nx); `band_center_lon`/`band_center_lat`
/// are the band's nx * (j1 - j0) centers (the global rows [j0, j1)).
axis::topology::UnstructuredMesh<Kokkos::HostSpace> build_band_mesh_curvilinear_with_global_corners(int nx, int j0, int j1,
                                                                                                    const std::vector<double>& full_center_lon,
                                                                                                    const std::vector<double>& full_center_lat,
                                                                                                    const std::vector<double>& band_center_lon,
                                                                                                    const std::vector<double>& band_center_lat);

/// Build the destination mesh of a HOST BLOCK: a logically rectangular nx x ny block of cells whose
/// corners are known exactly (the parent ESMF grid's corner stagger), so nothing is synthesized or
/// extrapolated at the block's edges. `center_lon`/`center_lat` are nx*ny (x fastest) and
/// `corner_lon`/`corner_lat` are (nx+1)*(ny+1) (x fastest, corner (i, j) at i + j*(nx+1)).
axis::topology::UnstructuredMesh<Kokkos::HostSpace> build_block_mesh_with_corners(int nx, int ny, const std::vector<double>& center_lon,
                                                                                  const std::vector<double>& center_lat,
                                                                                  const std::vector<double>& corner_lon,
                                                                                  const std::vector<double>& corner_lat);

/// A precomputed, reusable regridding plan for one stream variable.
///
/// The interpolation weights are expensive to build (ArborX BVH + polygon
/// overlap) but only depend on the source and destination grids, so they are
/// generated once and reused across every timestep.
///
/// For MPI parallelism the destination grid is partitioned into contiguous
/// latitude-row bands: this plan owns the weights for the rows [j0, j1) that
/// belong to the local rank. The source mesh remains global so overlaps near
/// band boundaries stay exact.
struct RegridPlan {
    axis::solver::InterpolationMatrix<Kokkos::HostSpace> matrix;  ///< CSR weights: global-source -> local-dst-band
    int j0 = 0;                                                   ///< first destination row owned by this rank
    int j1 = 0;                                                   ///< one-past-last destination row owned by this rank
    int file_nx = 0;                                              ///< source longitude count (from coords)
    int file_ny = 0;                                              ///< source latitude count (from coords)
    /// Exact source latitude-row window [src_j0, src_j0 + src_rows) that the
    /// weight matrix actually references (min/max column / file_nx). Band-scoped
    /// reads fetch only these rows instead of the full source record: under MPI
    /// this is the difference between every rank pulling the whole global field
    /// (16x replicated IO) and each rank pulling only its band's footprint.
    /// src_rows == 0 means "no window computed" (callers read full records);
    /// build_regrid_plan always sets it for built plans.
    int src_j0 = 0;
    int src_rows = 0;
    /// Source longitude-column window [src_i0, src_i0 + src_cols) the weights
    /// reference, as one interval that does not wrap: a block that straddles
    /// the source grid's seam gets the whole width. src_cols == 0 means "no
    /// column window" (reads take every column).
    int src_i0 = 0;
    int src_cols = 0;
    /// True when the weights are relative to the window (ufs-community/CECE#202):
    /// the matrix has src_rows * src_cols source cells, column (j - src_j0) *
    /// src_cols + (i - src_i0) for source cell (i, j), and the plan applies to
    /// a record of the window alone. A rank then holds neither a record buffer
    /// nor per-source-cell arrays of the whole source grid. False for a plan
    /// whose weights index the whole grid (a second-order conservative plan,
    /// whose reconstruction reaches source cells outside the window, and any
    /// plan assembled by hand).
    bool window_relative = false;
    /// How much of the source the weights were generated from: the cells of the
    /// source mesh (conservative) or the source samples (nearest neighbor)
    /// build_regrid_plan prepared. With `source_cut` they are the cells the
    /// destination can touch (cece_source_window.hpp), otherwise the whole grid.
    /// Zero for a plan without generated weights (identity, an empty band, a
    /// copy of a published plan keeps the publisher's values).
    std::size_t source_cells_built = 0;
    bool source_cut = false;
    std::uint64_t source_geometry_revision = 0;  ///< fingerprint of the loaded source snapshot
    bool identity = false;                       ///< copy source cells directly; no AXIS weights are applied
    bool built = false;                          ///< true once weights are generated

    /// Geometry of the record this plan applies to: the window for a
    /// window-relative plan, the whole source grid otherwise.
    [[nodiscard]] int record_j0() const noexcept {
        return window_relative ? src_j0 : 0;
    }
    [[nodiscard]] int record_rows() const noexcept {
        return window_relative ? src_rows : file_ny;
    }
    [[nodiscard]] int record_i0() const noexcept {
        return window_relative ? src_i0 : 0;
    }
    [[nodiscard]] int record_cols() const noexcept {
        return window_relative ? src_cols : file_nx;
    }
    /// Cells of one level of that record.
    [[nodiscard]] std::size_t record_cells() const noexcept {
        return static_cast<std::size_t>(std::max(record_rows(), 0)) * static_cast<std::size_t>(std::max(record_cols(), 0));
    }
};

/// Plans that streams with the same source grid can share (ufs-community/CECE#202).
///
/// A plan is cached per stream under a key that starts with the stream's file,
/// so twelve inventories on one 0.1 degree grid used to build twelve identical
/// plans on every rank: eight seconds and about a gibibyte of working memory
/// each. This second cache is keyed by what a plan is computed from, without
/// the file's name (shared_regrid_plan_key). build_regrid_plan consults it
/// right after the source coordinates are loaded, before any mesh or weight is
/// built, and returns a copy of a published plan on a hit. The copy is cheap:
/// the weight arrays are Kokkos views, so both plans refer to the same memory.
///
/// The owner publishes with publish_shared_regrid_plan once the plan is
/// accepted (the facade does so after the collective readiness gate).
struct SharedRegridPlans {
    /// Fingerprint of destination inputs build_regrid_plan cannot see, for
    /// instance the revision of the destination gridspec file. It may stay empty.
    std::string destination_tag;
    std::unordered_map<std::string, RegridPlan> plans;  ///< published plans by shared key
    std::string last_key;                               ///< out: shared key of the latest build that loaded its source geometry
    bool last_reused = false;                           ///< out: that build returned a copy of a published plan
};

/// Key of everything a plan build depends on apart from which file the source
/// geometry was read from: the loaded source snapshot (its fingerprint, which
/// covers the ordered coordinates, bounds, masks and the names of the
/// coordinate variables), the source geometry settings, the canonical method,
/// the destination band and a fingerprint of the destination.
std::string shared_regrid_plan_key(const GridGeometry& loaded_source, const GeometrySettings& source_settings, const std::string& canonical_method,
                                   int j0, int j1, const std::string& destination_fingerprint);

/// Fingerprint of the destination as build_regrid_plan receives it: dimensions,
/// ordered center coordinates, explicit corners when given, the destination
/// gridspec path and the destination geometry settings.
std::string regrid_destination_fingerprint(int nx, int ny, const std::vector<double>& target_lons, const std::vector<double>& target_lats,
                                           const std::filesystem::path& dst_gridspec_file, const GeometrySettings& destination_settings,
                                           const std::vector<double>* corner_lon, const std::vector<double>* corner_lat);

/// Publish a built plan under the key of the build that produced it (the
/// `last_key` of that build). Builds the plan's cached sparse operator first,
/// so every later copy shares it too. Returns false, and publishes nothing,
/// for an empty key or a plan that is not built.
bool publish_shared_regrid_plan(SharedRegridPlans& shared, const std::string& key, RegridPlan& plan);

/// Commit a locally built candidate plan only after collective readiness has
/// succeeded on every rank. Returns true only when the cache was updated.
bool publish_regrid_plan_if_ready(bool all_ranks_ready, const std::string& key, std::optional<RegridPlan>& candidate,
                                  std::unordered_map<std::string, RegridPlan>& plans);

/// Return true when source and target longitude/latitude coordinates describe
/// the same ordered spherical grid. Rectilinear (lon[nx], lat[ny]) and flattened curvilinear
/// (lon[nx*ny], lat[nx*ny]) representations may be mixed. Longitude values
/// that differ only by a 360-degree convention are considered equal.
bool same_spherical_grid_coordinates(int nx, int ny, const std::vector<double>& source_lons, const std::vector<double>& source_lats,
                                     const std::vector<double>& target_lons, const std::vector<double>& target_lats, double tolerance = 1.0e-10);

/// How build_regrid_plan prepares the source.
struct RegridBuildOptions {
    /// Prepare only the part of a rectilinear source the destination can touch
    /// (cece_source_window.hpp) instead of the whole grid. Off, every source
    /// is prepared whole, which is what the equivalence tests compare with.
    bool cut_source_to_block = true;
};

/// Build the interpolation weights for a rank-local destination row band
/// [j0, j1). Reads the source `lon`/`lat` coordinate variables from the open
/// AMIO dataset, prepares the source (the cells the band can touch for a
/// rectilinear source, else the whole grid), builds the destination sub-mesh
/// for the band, and generates the sparse weight matrix.
///
/// @return true on success; geometry and prerequisite failures throw RegridError.
/// `corner_lon`/`corner_lat`, when given, are the explicit destination corners of a host block
/// ((nx+1)*(ny+1) each) and require the whole block as the band ([j0, j1) == [0, ny)); they
/// take precedence over the destination gridspec and reconstruction settings.
/// `shared`, when given, is consulted after the source geometry is loaded: a
/// published plan for the same inputs is returned as a copy, with no mesh or
/// weight built (see SharedRegridPlans).
bool build_regrid_plan(amio_dataset_handle read_dataset, int nx, int ny, const std::vector<double>& target_lons,
                       const std::vector<double>& target_lats, const std::string& map_algo, int j0, int j1,
                       const std::filesystem::path& src_gridspec_file, const std::filesystem::path& dst_gridspec_file, RegridPlan& plan,
                       const GeometrySettings& source_settings = {}, const GeometrySettings& destination_settings = {},
                       const std::vector<double>* corner_lon = nullptr, const std::vector<double>* corner_lat = nullptr,
                       SharedRegridPlans* shared = nullptr, const RegridBuildOptions& options = {});

/// Apply a previously built plan to one source field snapshot, producing the
/// rank-local destination slice `local_dst` of size nx * (j1 - j0), laid out
/// row-major within the band (matching the global j-major layout).
///
/// @return true on success.
///
/// `view_data` is a record of the WHOLE source grid (file_nx * file_ny), for
/// every plan. For a window-relative plan the window is copied out of it
/// first; a caller that holds the window alone uses apply_regrid_plan_to_record.
bool apply_regrid_plan(const RegridPlan& plan, size_t time_offset, bool is_float, const void* view_data, int file_nx, int file_ny, int nx,
                       std::vector<double>& local_dst);

/// Make a built plan's weights relative to the source window they reference
/// (RegridPlan::window_relative). Sets src_j0/src_rows and src_i0/src_cols
/// from the columns the weights use and, when that window is smaller than the
/// source grid, replaces the matrix by one over the window's cells: the same
/// weights in the same order, columns renumbered, the per-source-cell
/// fractions and areas cut to the window. An identity plan becomes relative to
/// its band's rows. Returns true when the plan is window-relative afterwards.
/// Leaves the plan as it is, and returns false, when it is not built, has no
/// weights, carries a linear reconstruction, or uses the whole grid.
bool make_plan_window_relative(RegridPlan& plan);

/// What a plan generated from the whole grid holds for a source cell that no weight touches.
struct UntouchedSourceCell {
    double fraction = 0.0;     ///< the fraction such a cell has: 0 in a conservative plan, 1 in a nearest-neighbor plan
    bool area_of_cell = true;  ///< its area is the cell's (conservative); false: zero (samples have no area)
};

/// The same for a plan whose weights were generated over a box of the source
/// grid (`numbered_over`, see SourceCellBox) instead of the whole grid: the
/// weights are renumbered from the box to the window they use, which lies
/// inside the box except that its columns are one interval that does not wrap.
/// Window cells outside the box (between the two runs of a block on the seam)
/// are touched by no weight and get the fraction and area such a cell has in a
/// plan generated from the whole grid (`untouched`). Always
/// renumbers, also when the window is the whole grid. Returns false when the
/// matrix is not over the box's cells.
bool make_plan_window_relative(RegridPlan& plan, const SourceCellBox& numbered_over, const RectilinearSource& source,
                               const UntouchedSourceCell& untouched = {});

/// A fingerprint of a built plan's weights for comparing two builds of the
/// same plan (debug records): the number of weights, the sum of the source
/// cells they reference, numbered over the whole source grid whatever the
/// plan's own numbering is, and the sum of the weights.
struct RegridPlanFingerprint {
    std::size_t nnz = 0;
    std::uint64_t source_cell_sum = 0;
    double weight_sum = 0.0;
};
RegridPlanFingerprint regrid_plan_fingerprint(const RegridPlan& plan);

/// Apply a plan to one level of a record in the plan's own geometry
/// (plan.record_rows() x plan.record_cols(), row-major), producing the same
/// `local_dst` as apply_regrid_plan does from the whole grid's record.
bool apply_regrid_plan_to_record(const RegridPlan& plan, const double* record, std::size_t record_size, int nx, std::vector<double>& local_dst);

/// The part of a variable's per-record shape a plan's reads need: rows
/// [src_j0, src_j0 + src_rows) and columns [src_i0, src_i0 + src_cols) of the
/// last two dimensions, every index of the others. Returns false, and leaves
/// `bbox` alone, when the plan has no window or the shape's last two
/// dimensions are not the plan's source grid; the caller then reads the whole
/// record.
bool plan_read_window(const RegridPlan& plan, const amio_shape_t& record_shape, amio_bbox_t& bbox);

/// Put values read for the block [view_j0, view_j0 + view_rows) x [view_i0,
/// view_i0 + view_cols) of the source grid (`levels` levels, row-major within
/// a level) into the record the plan applies to, `levels` times
/// plan.record_cells(). Values that already have the record's geometry are
/// moved, not copied. Cells of the record the values do not cover are zero: a
/// plan never reads them, because its window is what its weights reference.
/// Returns false when the sizes disagree or the values do not cover the
/// plan's window.
bool fill_plan_record(const RegridPlan& plan, int levels, int view_j0, int view_rows, int view_i0, int view_cols, std::vector<double>&& values,
                      std::vector<double>& record);

}  // namespace cece::io

#endif  // CECE_REGRIDDER_UTILS_HPP
