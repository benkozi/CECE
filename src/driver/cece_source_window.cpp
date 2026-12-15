// SPDX-License-Identifier: Apache-2.0
// CECE — Community Emissions Computing Engine

#include "cece/cece_source_window.hpp"

#include <algorithm>
#include <axis/topology/mesh_builder.hpp>
#include <axis/topology/structured_grid.hpp>
#include <cmath>
#include <functional>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string>
#include <utility>

namespace cece::io {

namespace {

constexpr double kDegrees = 180.0 / std::numbers::pi;
/// Smallest step between neighboring centers a description accepts; AXIS's own
/// check of a rectilinear axis uses 1e-10, so an axis accepted here is accepted there.
constexpr double kMinimumStep = 1e-9;
/// A vertex or point this close to a pole (degrees) is at the pole.
constexpr double kPoleTolerance = 1e-9;

int corner_class(int corner, int count) {
    return corner == 0 ? 0 : (corner == count ? 2 : 1);
}

double wrapped(double degrees) {
    // Into [-180, 180).
    double value = std::fmod(degrees + 180.0, 360.0);
    if (value < 0.0) value += 360.0;
    return value - 180.0;
}

struct Vector {
    double x, y, z;
};
Vector cross(const Vector& a, const Vector& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
double dot(const Vector& a, const Vector& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
Vector on_sphere(double lon, double lat) {
    const double lambda = lon / kDegrees, phi = lat / kDegrees;
    return {std::cos(phi) * std::cos(lambda), std::cos(phi) * std::sin(lambda), std::sin(phi)};
}

/// Widen [lowest, highest] (degrees of latitude) by the part of the great-circle arc from `a`
/// to `b` that goes poleward of both ends. `whole_circle` is set for an arc whose ends are
/// opposite points: any great circle joins them.
void widen_by_arc(const Vector& a, const Vector& b, double& lowest, double& highest, bool& whole_circle) {
    const Vector normal = cross(a, b);
    const double length = std::sqrt(dot(normal, normal));
    if (length < 1e-14) {
        if (dot(a, b) < 0.0) whole_circle = true;
        return;
    }
    const Vector n{normal.x / length, normal.y / length, normal.z / length};
    // The circle's northernmost point is the pole's direction projected into its plane.
    const Vector top{-n.z * n.x, -n.z * n.y, 1.0 - n.z * n.z};
    const double top_length = std::sqrt(dot(top, top));
    if (top_length < 1e-14) return;  // the circle is the equator
    const Vector north{top.x / top_length, top.y / top_length, top.z / top_length};
    const Vector south{-north.x, -north.y, -north.z};
    const auto on_arc = [&](const Vector& p) { return dot(cross(a, p), n) >= 0.0 && dot(cross(p, b), n) >= 0.0; };
    const double apex = std::asin(std::clamp(north.z, -1.0, 1.0)) * kDegrees;
    if (on_arc(north)) highest = std::max(highest, apex);
    if (on_arc(south)) lowest = std::min(lowest, -apex);
}

/// Index of the value nearest to `target` in a strictly monotone array.
int nearest_index(const std::vector<double>& values, double target) {
    const bool ascending = values.back() > values.front();
    const auto first = values.begin(), last = values.end();
    const auto after = ascending ? std::lower_bound(first, last, target) : std::lower_bound(first, last, target, std::greater<double>());
    if (after == first) return 0;
    if (after == last) return static_cast<int>(values.size()) - 1;
    const int upper = static_cast<int>(after - first);
    return std::abs(values[upper] - target) < std::abs(values[upper - 1] - target) ? upper : upper - 1;
}

/// Rows and columns marked while a box is collected.
struct BoxMarks {
    const RectilinearSource& source;
    int margin;
    int row_first;
    int row_last = -1;
    std::vector<char> column;
    bool every_column = false;

    BoxMarks(const RectilinearSource& s, int m) : source(s), margin(std::max(m, 0)), row_first(s.ny), column(static_cast<std::size_t>(s.nx), 0) {}

    void rows(int first, int last) {
        row_first = std::min(row_first, std::max(first - margin, 0));
        row_last = std::max(row_last, std::min(last + margin, source.ny - 1));
    }
    /// Columns [first, last] of the grid and the margin around them, which goes around the seam of a grid that closes the circle.
    void columns(int first, int last) {
        if (every_column) return;
        if (last - first + 1 + 2 * margin >= source.nx) {
            every_column = true;
            return;
        }
        for (int c = first - margin; c <= last + margin; ++c) {
            if (c >= 0 && c < source.nx)
                column[static_cast<std::size_t>(c)] = 1;
            else if (source.closes_the_circle)
                column[static_cast<std::size_t>(((c % source.nx) + source.nx) % source.nx)] = 1;
        }
    }
    [[nodiscard]] SourceCellBox box() const {
        SourceCellBox result;
        if (row_last < row_first) return result;
        for (int c = 0; c < source.nx; ++c)
            if (every_column || column[static_cast<std::size_t>(c)]) result.columns.push_back(c);
        if (result.columns.empty()) return result;
        result.j0 = row_first;
        result.rows = row_last - row_first + 1;
        return result;
    }
};

}  // namespace

void RectilinearSource::cell_corners(int i, int j, double lon[4], double lat[4]) const {
    const int ci[4] = {i, i + 1, i + 1, i};
    const int cj[4] = {j, j, j + 1, j + 1};
    for (int v = 0; v < 4; ++v) {
        lon[v] = corner_lon[static_cast<std::size_t>(corner_class(cj[v], ny))][static_cast<std::size_t>(ci[v])];
        lat[v] = corner_lat[static_cast<std::size_t>(corner_class(ci[v], nx))][static_cast<std::size_t>(cj[v])];
    }
}

double RectilinearSource::cell_area(int i, int j) const {
    // As AXIS computes the area of a cell of a rectilinear grid, from the same three corners.
    double lon[4], lat[4];
    cell_corners(i, j, lon, lat);
    const double radians = std::numbers::pi / 180.0;
    const double west = lon[0], east = lon[1], south = lat[0], north = lat[3];
    const double delta_lon = std::abs(east - west) * radians;
    const double south_rad = std::fmin(south, north) * radians;
    const double north_rad = std::fmax(south, north) * radians;
    return delta_lon * (std::sin(north_rad) - std::sin(south_rad));
}

std::optional<RectilinearSource> rectilinear_source(const GridGeometry& geometry, const GeometrySettings& settings) {
    const bool gridspec = !settings.gridspec_file.empty() && settings.gridspec_file != "none" && settings.gridspec_file != "NONE";
    if (gridspec || geometry.coordinate_system != axis::topology::CoordinateSystem::SphericalDeg || geometry.centers_curvilinear || geometry.nx < 2 ||
        geometry.ny < 2 || geometry.center_lon.size() != static_cast<std::size_t>(geometry.nx) ||
        geometry.center_lat.size() != static_cast<std::size_t>(geometry.ny) || !geometry.mask.empty() || geometry.supplied_cells ||
        !geometry.corner_lon.empty() || !geometry.corner_lat.empty() || geometry.has_explicit_bounds || geometry.has_cell_geometry)
        return std::nullopt;
    if (settings.reconstruction != ReconstructionModel::None && settings.reconstruction != ReconstructionModel::RectilinearMidpoint)
        return std::nullopt;

    const auto& lon = geometry.center_lon;
    const auto& lat = geometry.center_lat;
    for (const double value : lon)
        if (!std::isfinite(value)) return std::nullopt;
    for (const double value : lat)
        if (!std::isfinite(value) || std::abs(value) > 90.0) return std::nullopt;
    double widest_step = 0.0;
    for (std::size_t i = 1; i < lon.size(); ++i) {
        const double step = lon[i] - lon[i - 1];
        if (!(step > kMinimumStep) || step >= 180.0) return std::nullopt;
        widest_step = std::max(widest_step, step);
    }
    const double span = lon.back() - lon.front();
    if (span >= 360.0 - kMinimumStep) return std::nullopt;
    const double direction = lat[1] - lat[0];
    for (std::size_t j = 1; j < lat.size(); ++j) {
        const double step = lat[j] - lat[j - 1];
        if (!(std::abs(step) > kMinimumStep) || step * direction <= 0.0) return std::nullopt;
    }

    RectilinearSource source;
    source.nx = geometry.nx;
    source.ny = geometry.ny;
    source.center_lon = lon;
    source.center_lat = lat;
    // The gap between the last and the first column is a step like the others.
    source.closes_the_circle = 360.0 - span <= 1.5 * widest_step;
    if (settings.reconstruction == ReconstructionModel::None) return source;

    const auto seam = settings.longitude_periodicity.value_or(axis::topology::LongitudePeriodicity{});
    if (!seam.increasing || !std::isfinite(seam.period) || seam.period != 360.0) return std::nullopt;

    // The corner lattice of the whole grid, from the kernel that makes it. A
    // corner's longitude is a fixed combination of the two neighboring column
    // centers, with weights that depend only on the class of its corner row,
    // so a grid of all the columns and three rows has every value: corner row
    // 0 is a first row, 1 an interior one, 3 a last one. Likewise three
    // columns and all the rows for the latitudes.
    const auto nx = static_cast<std::size_t>(source.nx), ny = static_cast<std::size_t>(source.ny);
    try {
        Kokkos::View<double*, Kokkos::HostSpace> thin_lon("source_window_thin_lon", nx * 3), thin_lat("source_window_thin_lat", nx * 3);
        for (std::size_t r = 0; r < 3; ++r) {
            for (std::size_t i = 0; i < nx; ++i) {
                thin_lon(i + r * nx) = lon[i];
                thin_lat(i + r * nx) = lat[std::min(r, ny - 1)];
            }
        }
        Kokkos::View<double*, Kokkos::HostSpace> corner_lon, corner_lat;
        axis::topology::synthesize_band_corners<Kokkos::HostSpace>(nx, 3, thin_lon, thin_lat, 0, 3, seam, corner_lon, corner_lat);
        const std::size_t corner_row[3] = {0, 1, 3};
        for (std::size_t k = 0; k < 3; ++k) {
            source.corner_lon[k].resize(nx + 1);
            for (std::size_t ci = 0; ci <= nx; ++ci) source.corner_lon[k][ci] = corner_lon(ci + corner_row[k] * (nx + 1));
        }
        Kokkos::View<double*, Kokkos::HostSpace> side_lon("source_window_side_lon", 3 * ny), side_lat("source_window_side_lat", 3 * ny);
        for (std::size_t j = 0; j < ny; ++j) {
            for (std::size_t c = 0; c < 3; ++c) {
                side_lon(c + j * 3) = lon[std::min(c, nx - 1)];
                side_lat(c + j * 3) = lat[j];
            }
        }
        Kokkos::View<double*, Kokkos::HostSpace> side_corner_lon, side_corner_lat;
        axis::topology::synthesize_band_corners<Kokkos::HostSpace>(3, ny, side_lon, side_lat, 0, ny, seam, side_corner_lon, side_corner_lat);
        const std::size_t corner_column[3] = {0, 1, 3};
        for (std::size_t k = 0; k < 3; ++k) {
            source.corner_lat[k].resize(ny + 1);
            for (std::size_t cj = 0; cj <= ny; ++cj) source.corner_lat[k][cj] = side_corner_lat(corner_column[k] + cj * 4);
        }
    } catch (const std::exception&) {
        return std::nullopt;  // the whole grid's preparation reports what is wrong with it
    }
    for (const auto& values : source.corner_lon)
        for (const double value : values)
            if (!std::isfinite(value)) return std::nullopt;
    for (const auto& values : source.corner_lat)
        for (const double value : values)
            if (!std::isfinite(value)) return std::nullopt;
    source.has_cells = true;
    source.metadata = {axis::topology::GeometryProvenance::DeclaredGridModel, axis::topology::BoundaryModel::ConstantLatitude,
                       axis::topology::AreaModel::ConstantLatitudeStrip, seam};
    return source;
}

SourceCellBox source_box_for_cells(const RectilinearSource& source, const axis::topology::UnstructuredMesh<Kokkos::HostSpace>& destination,
                                   int margin) {
    if (!source.has_cells || destination.coord_system() != axis::topology::CoordinateSystem::SphericalDeg) return {};
    const auto nodes = destination.node_coords_view();
    const auto offsets = destination.conn_offsets_view();
    const auto indices = destination.conn_indices_view();
    if (nodes.extent(1) != 2) return {};

    // Extent of every source column and row, in increasing order of the coordinate.
    const auto nx = static_cast<std::size_t>(source.nx), ny = static_cast<std::size_t>(source.ny);
    std::vector<double> west(nx), east(nx), south(ny), north(ny);
    for (std::size_t i = 0; i < nx; ++i) {
        west[i] = std::min(source.corner_lon[1][i], source.corner_lon[1][i + 1]);
        east[i] = std::max(source.corner_lon[1][i], source.corner_lon[1][i + 1]);
    }
    const bool rows_ascend = source.center_lat.back() > source.center_lat.front();
    for (std::size_t j = 0; j < ny; ++j) {
        const std::size_t row = rows_ascend ? j : ny - 1 - j;
        south[j] = std::min(source.corner_lat[1][row], source.corner_lat[1][row + 1]);
        north[j] = std::max(source.corner_lat[1][row], source.corner_lat[1][row + 1]);
    }
    // A row whose extent reaches a pole: its cells meet there whatever their longitude.
    const auto reaches_pole = [&](std::size_t ordered) {
        return north[ordered] >= 90.0 - kPoleTolerance || south[ordered] <= -90.0 + kPoleTolerance;
    };

    BoxMarks marks(source, margin);
    std::size_t ordered_first = ny, ordered_last = 0;
    bool any = false;
    std::vector<double> lon, lat;
    for (std::size_t cell = 0; cell < destination.n_cells(); ++cell) {
        lon.clear();
        lat.clear();
        bool at_north_pole = false, at_south_pole = false;
        for (auto k = static_cast<std::size_t>(offsets(cell)); k < static_cast<std::size_t>(offsets(cell + 1)); ++k) {
            const auto node = static_cast<std::size_t>(indices(k));
            const double node_lon = nodes(node, 0), node_lat = nodes(node, 1);
            if (!std::isfinite(node_lon) || !std::isfinite(node_lat)) return {};
            if (node_lat >= 90.0 - kPoleTolerance) {
                at_north_pole = true;  // a vertex at a pole has no longitude
            } else if (node_lat <= -90.0 + kPoleTolerance) {
                at_south_pole = true;
            } else {
                lon.push_back(node_lon);
                lat.push_back(node_lat);
            }
        }
        if (lon.empty()) continue;
        double lowest = *std::min_element(lat.begin(), lat.end()), highest = *std::max_element(lat.begin(), lat.end());
        // Longitudes followed around the cell from its first vertex; a full turn means a pole is inside.
        double low_lon = lon[0], high_lon = lon[0], running = lon[0], turn = 0.0;
        bool every_column = false, whole_circle = false;
        const std::size_t count = lon.size();
        for (std::size_t v = 0; v < count; ++v) {
            const std::size_t next = (v + 1) % count;
            const double step = wrapped(lon[next] - lon[v]);
            if (std::abs(step) >= 180.0 - 1e-6) every_column = true;  // an edge over a pole
            turn += step;
            if (next != 0) {
                running += step;
                low_lon = std::min(low_lon, running);
                high_lon = std::max(high_lon, running);
            }
            widen_by_arc(on_sphere(lon[v], lat[v]), on_sphere(lon[next], lat[next]), lowest, highest, whole_circle);
        }
        const bool pole_inside = std::abs(turn) > 180.0;
        if (pole_inside || whole_circle) {
            every_column = true;
            double mean = 0.0;
            for (const double value : lat) mean += value;
            (mean >= 0.0 ? highest : lowest) = mean >= 0.0 ? 90.0 : -90.0;
        }
        if (at_north_pole) highest = 90.0;
        if (at_south_pole) lowest = -90.0;

        // Rows whose extent meets [lowest, highest].
        const auto first = static_cast<std::size_t>(std::lower_bound(north.begin(), north.end(), lowest) - north.begin());
        const auto after = static_cast<std::size_t>(std::upper_bound(south.begin(), south.end(), highest) - south.begin());
        if (first >= after) continue;  // beyond the source's latitudes
        any = true;
        ordered_first = std::min(ordered_first, first);
        ordered_last = std::max(ordered_last, after - 1);

        if (every_column || high_lon - low_lon >= 360.0 - 1e-9) {
            marks.every_column = true;
            continue;
        }
        // Columns whose extent meets [low_lon, high_lon], in whichever turn of the circle.
        const auto first_turn = static_cast<long>(std::ceil((west.front() - high_lon) / 360.0));
        const auto last_turn = static_cast<long>(std::floor((east.back() - low_lon) / 360.0));
        for (long k = first_turn; k <= last_turn; ++k) {
            const double low = low_lon + 360.0 * static_cast<double>(k), high = high_lon + 360.0 * static_cast<double>(k);
            const auto column_first = static_cast<std::size_t>(std::lower_bound(east.begin(), east.end(), low) - east.begin());
            const auto column_after = static_cast<std::size_t>(std::upper_bound(west.begin(), west.end(), high) - west.begin());
            if (column_first < column_after) marks.columns(static_cast<int>(column_first), static_cast<int>(column_after) - 1);
        }
    }
    if (!any) return {};
    // In the order of the grid's rows, with the margin.
    const auto to_row = [&](std::size_t ordered) { return static_cast<int>(rows_ascend ? ordered : ny - 1 - ordered); };
    marks.rows(std::min(to_row(ordered_first), to_row(ordered_last)), std::max(to_row(ordered_first), to_row(ordered_last)));
    for (int row = marks.row_first; row <= marks.row_last; ++row) {
        const auto ordered = rows_ascend ? static_cast<std::size_t>(row) : ny - 1 - static_cast<std::size_t>(row);
        if (reaches_pole(ordered)) marks.every_column = true;
    }
    return marks.box();
}

SourceCellBox source_box_for_points(const RectilinearSource& source, const double* lon, const double* lat, std::size_t count, int margin) {
    if (lon == nullptr || lat == nullptr || source.nx < 2 || source.ny < 2) return {};
    BoxMarks marks(source, margin);
    const double first_center = source.center_lon.front();
    for (std::size_t k = 0; k < count; ++k) {
        if (!std::isfinite(lon[k]) || !std::isfinite(lat[k])) return {};
        const int row = nearest_index(source.center_lat, lat[k]);
        marks.rows(row, row);
        if (std::abs(lat[k]) >= 90.0 - 1e-6) {
            marks.every_column = true;  // at a pole every column is as near
            continue;
        }
        // The point's longitude in the turn of the circle that starts at the first center, and one turn back.
        const double turned = lon[k] - 360.0 * std::floor((lon[k] - first_center) / 360.0);
        const int ahead = nearest_index(source.center_lon, turned);
        const int behind = nearest_index(source.center_lon, turned - 360.0);
        const double ahead_distance = std::abs(wrapped(source.center_lon[static_cast<std::size_t>(ahead)] - turned));
        const double behind_distance = std::abs(wrapped(source.center_lon[static_cast<std::size_t>(behind)] - turned));
        const int column = behind_distance < ahead_distance ? behind : ahead;
        marks.columns(column, column);
        // Equally near on both sides of the seam: keep both.
        if (behind != ahead && behind_distance == ahead_distance) marks.columns(behind, behind);
    }
    return marks.box();
}

axis::topology::UnstructuredMesh<Kokkos::HostSpace> build_source_box_mesh(const RectilinearSource& source, const SourceCellBox& box) {
    if (!source.has_cells) throw std::invalid_argument("build_source_box_mesh: the source has centers only");
    if (box.j0 < 0 || box.rows < 0 || box.j0 + box.rows > source.ny)
        throw std::invalid_argument("build_source_box_mesh: rows outside the source grid");
    const std::size_t columns = box.columns.size();
    const std::size_t cells = box.cells();
    if (cells > static_cast<std::size_t>(std::numeric_limits<axis::index_t>::max()) / 4)
        throw std::invalid_argument("build_source_box_mesh: too many cells");
    Kokkos::View<double**, Kokkos::LayoutLeft, Kokkos::HostSpace> nodes(Kokkos::view_alloc(Kokkos::WithoutInitializing, "source_box_nodes"),
                                                                        cells * 4, 2);
    Kokkos::View<axis::index_t*, Kokkos::HostSpace> offsets(Kokkos::view_alloc(Kokkos::WithoutInitializing, "source_box_offsets"), cells + 1);
    Kokkos::View<axis::index_t*, Kokkos::HostSpace> indices(Kokkos::view_alloc(Kokkos::WithoutInitializing, "source_box_indices"), cells * 4);
    Kokkos::View<double*, Kokkos::HostSpace> areas(Kokkos::view_alloc(Kokkos::WithoutInitializing, "source_box_areas"), cells);
    for (int r = 0; r < box.rows; ++r) {
        for (std::size_t c = 0; c < columns; ++c) {
            const int i = box.columns[c];
            if (i < 0 || i >= source.nx) throw std::invalid_argument("build_source_box_mesh: column outside the source grid");
            const std::size_t cell = static_cast<std::size_t>(r) * columns + c, first = cell * 4;
            double lon[4], lat[4];
            source.cell_corners(i, box.j0 + r, lon, lat);
            offsets(cell) = static_cast<axis::index_t>(first);
            for (std::size_t v = 0; v < 4; ++v) {
                nodes(first + v, 0) = lon[v];
                nodes(first + v, 1) = lat[v];
                indices(first + v) = static_cast<axis::index_t>(first + v);
            }
            areas(cell) = source.cell_area(i, box.j0 + r);
        }
    }
    offsets(cells) = static_cast<axis::index_t>(cells * 4);
    return axis::topology::make_unstructured(std::move(nodes), std::move(offsets), std::move(indices), axis::topology::CoordinateSystem::SphericalDeg,
                                             std::move(areas), Kokkos::View<int*, Kokkos::HostSpace>{}, source.metadata);
}

bool source_box_ring_is_unused(const RectilinearSource& source, const SourceCellBox& box, const axis::index_t* columns, std::size_t count) {
    if (box.empty()) return count == 0;
    const std::size_t width = box.columns.size();
    // A column of the box is on the ring when a neighbor it has in the grid is not in the box.
    std::vector<char> in_box(static_cast<std::size_t>(source.nx), 0);
    for (const int column : box.columns) in_box[static_cast<std::size_t>(column)] = 1;
    std::vector<char> column_on_ring(width, 0);
    for (std::size_t c = 0; c < width; ++c) {
        for (const int step : {-1, 1}) {
            int neighbor = box.columns[c] + step;
            if (neighbor < 0 || neighbor >= source.nx) {
                if (!source.closes_the_circle) continue;  // the edge of the grid
                neighbor = (neighbor + source.nx) % source.nx;
            }
            if (!in_box[static_cast<std::size_t>(neighbor)]) column_on_ring[c] = 1;
        }
    }
    const bool first_row_on_ring = box.j0 > 0;
    const bool last_row_on_ring = box.j0 + box.rows < source.ny;
    for (std::size_t k = 0; k < count; ++k) {
        const auto cell = static_cast<std::size_t>(columns[k]);
        if (columns[k] < 0 || cell >= box.cells()) return false;
        const std::size_t row = cell / width, column = cell % width;
        if ((row == 0 && first_row_on_ring) || (row + 1 == static_cast<std::size_t>(box.rows) && last_row_on_ring) || column_on_ring[column])
            return false;
    }
    return true;
}

}  // namespace cece::io
