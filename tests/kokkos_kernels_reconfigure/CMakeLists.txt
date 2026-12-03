# A stand-in for the part of a Kokkos Kernels configure that decides its
# options, run by tests/test_scripts.py against the real Kokkos Kernels source
# (scripts/fetch_deps.sh puts it in deps/kokkos-kernels). No compiler is used.
#
#   CECE_TEST_KK_SOURCE     the Kokkos Kernels source directory
#   CECE_TEST_CECE_OPTIONS  ON: include cmake/CeceKokkosKernelsOptions.cmake
#                           first, as CECE's CMakeLists.txt does
cmake_minimum_required(VERSION 3.20)
project(cece_kokkos_kernels_reconfigure LANGUAGES NONE)

if(CECE_TEST_CECE_OPTIONS)
  include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/CeceKokkosKernelsOptions.cmake")
endif()

# What HELM AXIS asks of a Kokkos Kernels it builds from source.
set(KokkosKernels_ADD_DEFAULT_ETI OFF CACHE BOOL "" FORCE)

# The same files, in the same order, as Kokkos Kernels' own CMakeLists.txt.
include("${CECE_TEST_KK_SOURCE}/cmake/fake_tribits.cmake")
kokkoskernels_add_option(
  "ADD_DEFAULT_ETI" ON BOOL "Whether to include a set of default ETI instantiations"
)
include("${CECE_TEST_KK_SOURCE}/cmake/kokkoskernels_eti_layouts.cmake")
include("${CECE_TEST_KK_SOURCE}/cmake/kokkoskernels_features.cmake")
