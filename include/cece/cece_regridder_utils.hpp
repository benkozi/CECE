// SPDX-License-Identifier: Apache-2.0
// CECE — Chemical Emissions Coupling Engine
// Copyright (c) HELM Project Contributors

#ifndef CECE_REGRIDDER_UTILS_HPP
#define CECE_REGRIDDER_UTILS_HPP

#include <amio/amio.h>

#include <Kokkos_Core.hpp>
#include <axis/axis.hpp>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "cece/cece_grid_geometry.hpp"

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
                                                                    const std::vector<double>& lats, const std::string& gridspec_file = "");

/// Convenience overload that builds a whole-grid mesh (band offset `j0 = 0`).
inline axis::topology::UnstructuredMesh<Kokkos::HostSpace> build_axis_mesh(int nx, int ny, const std::vector<double>& lons,
                                                                           const std::vector<double>& lats, const std::string& gridspec_file = "") {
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
    std::uint64_t source_geometry_revision = 0;  ///< fingerprint of the loaded source snapshot
    bool identity = false;                       ///< copy source cells directly; no AXIS weights are applied
    bool built = false;                          ///< true once weights are generated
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
                                           const std::string& dst_gridspec_file, const GeometrySettings& destination_settings,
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

/// Build the interpolation weights for a rank-local destination row band
/// [j0, j1). Reads the source `lon`/`lat` coordinate variables from the open
/// AMIO dataset to construct the (global) source mesh, builds the destination
/// sub-mesh for the band, and generates the sparse weight matrix.
///
/// @return true on success; geometry and prerequisite failures throw RegridError.
/// `corner_lon`/`corner_lat`, when given, are the explicit destination corners of a host block
/// ((nx+1)*(ny+1) each) and require the whole block as the band ([j0, j1) == [0, ny)); they
/// take precedence over the destination gridspec and reconstruction settings.
/// `shared`, when given, is consulted after the source geometry is loaded: a
/// published plan for the same inputs is returned as a copy, with no mesh or
/// weight built (see SharedRegridPlans).
bool build_regrid_plan(amio_dataset_handle read_dataset, int nx, int ny, const std::vector<double>& target_lons,
                       const std::vector<double>& target_lats, const std::string& map_algo, int j0, int j1, const std::string& src_gridspec_file,
                       const std::string& dst_gridspec_file, RegridPlan& plan, const GeometrySettings& source_settings = {},
                       const GeometrySettings& destination_settings = {}, const std::vector<double>* corner_lon = nullptr,
                       const std::vector<double>* corner_lat = nullptr, SharedRegridPlans* shared = nullptr);

/// Apply a previously built plan to one source field snapshot, producing the
/// rank-local destination slice `local_dst` of size nx * (j1 - j0), laid out
/// row-major within the band (matching the global j-major layout).
///
/// @return true on success.
bool apply_regrid_plan(const RegridPlan& plan, size_t time_offset, bool is_float, const void* view_data, int file_nx, int file_ny, int nx,
                       std::vector<double>& local_dst);

}  // namespace cece::io

#endif  // CECE_REGRIDDER_UTILS_HPP
