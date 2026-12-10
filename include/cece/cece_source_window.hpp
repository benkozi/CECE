// SPDX-License-Identifier: Apache-2.0
// CECE — Community Emissions Computing Engine

#ifndef CECE_SOURCE_WINDOW_HPP
#define CECE_SOURCE_WINDOW_HPP

/**
 * @file cece_source_window.hpp
 * @brief The part of a rectilinear source grid a destination block can touch.
 *
 * The weights of a host block reference a small rectangle of the source grid,
 * but the source was prepared whole on every rank: a mesh of all its cells for
 * a conservative plan, a sample for each of its centers for a nearest-neighbor
 * plan. At 0.1 degree that is 6.48 million cells and about a gibibyte of
 * working memory per plan build (ufs-community/CECE#202).
 *
 * For a rectilinear source the cells follow from two one-dimensional axes, so
 * any subset of them can be made without the rest. These functions describe
 * such a source (RectilinearSource), find the rows and columns a destination
 * can touch (SourceCellBox) and build the mesh of those cells alone, each cell
 * with the corners and the area it has in the mesh of the whole grid.
 */

#include <Kokkos_Core.hpp>
#include <array>
#include <axis/topology/enums.hpp>
#include <axis/topology/unstructured_mesh.hpp>
#include <axis/types.hpp>
#include <cstddef>
#include <optional>
#include <vector>

#include "cece/cece_grid_geometry.hpp"

namespace cece::io {

/// Source rows and columns kept around what a destination touches. Two is one
/// more than any cell or nearest center the geometry can miss by rounding.
inline constexpr int kSourceBoxMargin = 2;

/// Cells of a rectilinear source grid: rows [j0, j0 + rows) by the listed
/// columns, which are increasing and need not be contiguous (a block on the
/// grid's seam has two runs). Cell (columns[c], j0 + r) is cell
/// r * columns.size() + c of the box: the order of the grid's own numbering.
struct SourceCellBox {
    int j0 = 0;
    int rows = 0;
    std::vector<int> columns;

    [[nodiscard]] std::size_t cells() const noexcept {
        return rows > 0 ? static_cast<std::size_t>(rows) * columns.size() : 0;
    }
    [[nodiscard]] bool empty() const noexcept {
        return cells() == 0;
    }
    /// Every cell of an nx x ny grid.
    [[nodiscard]] bool is_whole(int nx, int ny) const noexcept {
        return j0 == 0 && rows == ny && columns.size() == static_cast<std::size_t>(nx);
    }
};

/// A rectilinear source grid described by its axes: what its cells are without
/// a mesh of them. `has_cells` is false for a grid of centers only (enough for
/// a nearest-neighbor plan).
///
/// The corners are those of the whole grid's mesh, number for number. That
/// mesh takes its corner lattice from AXIS's corner synthesis, whose result at
/// corner (ci, cj) depends on ci and on whether cj is the first, an interior or
/// the last corner row (and the reverse for latitude), so one array per class
/// reproduces it: corner_lon[row class][ci] and corner_lat[column class][cj],
/// class 0 for the first corner row or column, 1 for an interior one, 2 for
/// the last.
struct RectilinearSource {
    int nx = 0;
    int ny = 0;
    std::vector<double> center_lon;  ///< nx, strictly increasing
    std::vector<double> center_lat;  ///< ny, strictly monotone
    bool closes_the_circle = false;  ///< the columns go once around: column nx-1 is the neighbor of column 0
    bool has_cells = false;
    std::array<std::vector<double>, 3> corner_lon;  ///< [row class][nx + 1]
    std::array<std::vector<double>, 3> corner_lat;  ///< [column class][ny + 1]
    axis::topology::GeometryMetadata metadata{};    ///< of the whole grid's mesh

    /// Corners of cell (i, j) in the mesh's order: lower-left, lower-right, upper-right, upper-left.
    void cell_corners(int i, int j, double lon[4], double lat[4]) const;
    /// Area of cell (i, j) on the unit sphere, as the whole grid's mesh has it.
    [[nodiscard]] double cell_area(int i, int j) const;
};

/// Describe a loaded source grid by its axes, when it can be: a spherical grid
/// in degrees with one-dimensional, finite, strictly increasing longitudes and
/// strictly monotone latitudes, no mask and no cells or bounds of its own.
/// With `settings.reconstruction == RectilinearMidpoint` the description has
/// the cells that reconstruction gives; with no reconstruction it has centers
/// only. Any other source (curvilinear, with bounds or a gridspec, another
/// reconstruction) has no such description and nullopt is returned: it is
/// prepared whole, as before.
std::optional<RectilinearSource> rectilinear_source(const GridGeometry& geometry, const GeometrySettings& settings);

/// The source cells the cells of `destination` can overlap: the rows and
/// columns whose extent meets a destination cell's, with `margin` more on each
/// side. A destination cell that contains a pole, and a box that reaches a
/// polar row of the source, take every column. Empty when nothing can overlap
/// (a regional source elsewhere) or the destination is not a mesh in degrees.
SourceCellBox source_box_for_cells(const RectilinearSource& source, const axis::topology::UnstructuredMesh<Kokkos::HostSpace>& destination,
                                   int margin = kSourceBoxMargin);

/// The source cells whose center can be the nearest to one of `count` points
/// (longitude, latitude in degrees): the row and column nearest to each point,
/// with `margin` more on each side.
SourceCellBox source_box_for_points(const RectilinearSource& source, const double* lon, const double* lat, std::size_t count,
                                    int margin = kSourceBoxMargin);

/// The mesh of the box's cells, in the box's order, each cell with the four
/// corners and the area it has in the mesh of the whole grid. Requires
/// `source.has_cells`.
axis::topology::UnstructuredMesh<Kokkos::HostSpace> build_source_box_mesh(const RectilinearSource& source, const SourceCellBox& box);

/// Whether a box was large enough for the weights computed over it: true when
/// none of the box cells the weights use (`columns`, numbered over the box) is
/// on the box's outer ring, where a neighbor in the grid is not in the box.
/// What a connected destination touches is connected, so an unused ring means
/// nothing beyond it is touched either.
bool source_box_ring_is_unused(const RectilinearSource& source, const SourceCellBox& box, const axis::index_t* columns, std::size_t count);

}  // namespace cece::io

#endif  // CECE_SOURCE_WINDOW_HPP
