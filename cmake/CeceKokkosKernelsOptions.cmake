# Options for a Kokkos Kernels that is built from source: HELM AXIS's
# FetchContent, or the sources scripts/fetch_deps.sh fetched. Included before
# HELM is added. An installed Kokkos Kernels does not read them.
#
# HELM AXIS builds Kokkos Kernels without its default instantiations, so
# LayoutLeft is not instantiated. Kokkos Kernels 5.1.1 then turns
# SUPERNODAL_SPTRSV off by force-caching KOKKOSKERNELS_ENABLE_SUPERNODAL_SPTRSV,
# an upper-case spelling that its own option check (cmake/fake_tribits.cmake)
# takes for a misspelt option on the next configure of the same build
# directory, which fails with "You provided KOKKOSKERNELS_ENABLE_SUPERNODAL_SPTRSV
# but Kokkos Kernels understands KokkosKernels_ENABLE_SUPERNODAL_SPTRSV".
# With the option off from the start that entry is never written. CECE does
# not use the feature, and without LayoutLeft it cannot be on.
set(
  KokkosKernels_ENABLE_SUPERNODAL_SPTRSV
  OFF
  CACHE BOOL
  "Off: see cmake/CeceKokkosKernelsOptions.cmake"
  FORCE
)
# A build directory configured before this file existed has the entry: drop
# it, so that the directory configures again without being deleted.
unset(KOKKOSKERNELS_ENABLE_SUPERNODAL_SPTRSV CACHE)
