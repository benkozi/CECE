/**
 * @file cece_netcdf_chunk_cache.cpp
 * @brief The netCDF chunk cache a stream's file is opened with.
 */

#include "cece/cece_netcdf_chunk_cache.hpp"

#include <netcdf.h>

namespace cece::io {

NetcdfDefaultChunkCache::NetcdfDefaultChunkCache(int bytes) noexcept {
    if (bytes < 0) {
        return;
    }
    if (nc_get_chunk_cache(&previous_bytes_, &previous_slots_, &previous_preemption_) != NC_NOERR) {
        previous_bytes_ = 0;
        return;
    }
    active_ = nc_set_chunk_cache(static_cast<std::size_t>(bytes), previous_slots_, previous_preemption_) == NC_NOERR;
    if (!active_) {
        previous_bytes_ = 0;
    }
}

NetcdfDefaultChunkCache::~NetcdfDefaultChunkCache() {
    if (active_) {
        (void)nc_set_chunk_cache(previous_bytes_, previous_slots_, previous_preemption_);
    }
}

}  // namespace cece::io
