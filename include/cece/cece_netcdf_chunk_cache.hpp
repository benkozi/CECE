/**
 * @file cece_netcdf_chunk_cache.hpp
 * @brief The netCDF chunk cache a stream's file is opened with.
 *
 * netCDF keeps a cache of uncompressed chunks for every chunked variable of an
 * open file. Its size is the library's process-wide default at the moment the
 * file is opened (64 MiB in common builds), and a cache fills as the variable
 * is read. The driver reads a record's window in one call and keeps the file
 * open for the whole run, so a filled cache is never read again and stays
 * resident: about 60 MiB per chunked variable on every rank (CECE#202).
 *
 * NetcdfDefaultChunkCache sets that default for the lifetime of the object and
 * puts the previous value back, so the driver can open its input files with a
 * small cache and leave the default as the host model set it.
 */

#ifndef CECE_NETCDF_CHUNK_CACHE_HPP
#define CECE_NETCDF_CHUNK_CACHE_HPP

#include <cstddef>

namespace cece::io {

/// Default of `driver.netcdf_chunk_cache_bytes`: 1 MiB.
inline constexpr int kDefaultNetcdfChunkCacheBytes = 1048576;

/// `driver.netcdf_chunk_cache_bytes` value that leaves netCDF's default in place.
inline constexpr int kKeepNetcdfChunkCache = -1;

/// Sets netCDF's process-wide default chunk cache size while it lives.
class NetcdfDefaultChunkCache {
   public:
    /// @param bytes cache size for files opened while this object lives; a
    ///        negative value changes nothing.
    explicit NetcdfDefaultChunkCache(int bytes) noexcept;
    ~NetcdfDefaultChunkCache();

    NetcdfDefaultChunkCache(const NetcdfDefaultChunkCache&) = delete;
    NetcdfDefaultChunkCache& operator=(const NetcdfDefaultChunkCache&) = delete;

    /// True when the default was changed and will be put back.
    bool active() const noexcept {
        return active_;
    }

    /// The default found at construction (0 when not active).
    std::size_t previous_bytes() const noexcept {
        return previous_bytes_;
    }

   private:
    bool active_ = false;
    std::size_t previous_bytes_ = 0;
    std::size_t previous_slots_ = 0;
    float previous_preemption_ = 0.0F;
};

}  // namespace cece::io

#endif  // CECE_NETCDF_CHUNK_CACHE_HPP
