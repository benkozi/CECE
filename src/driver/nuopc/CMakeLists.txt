# Set a unified, shared Fortran module output directory
set(CMAKE_Fortran_MODULE_DIRECTORY ${CMAKE_BINARY_DIR}/modules)

# -----------------------------------------------------------------------
# NUOPC Model Cap target for CECE
# -----------------------------------------------------------------------
# Compile the official production-grade NUOPC Cap as a static library
add_library(cece_nuopc_cap STATIC cece_cap.F90 cece_cap_grid.F90)

# The module directory and the CECE libraries are build-tree dependencies of
# the cap: BUILD_INTERFACE keeps them out of the interface exported below.
target_include_directories(
  cece_nuopc_cap
  PUBLIC ${ESMF_INCLUDE_DIRS} $<BUILD_INTERFACE:${CMAKE_Fortran_MODULE_DIRECTORY}>
)

target_link_libraries(cece_nuopc_cap PUBLIC $<BUILD_INTERFACE:cece> ESMF::ESMF ${ESMF_LIBRARIES})

if(TARGET MPI::MPI_Fortran)
  target_link_libraries(cece_nuopc_cap PUBLIC MPI::MPI_Fortran)
endif()

# A host model that exports the library it links the cap into (the UFS weather
# model: install(EXPORT ufs-config)) needs the cap in an installed export set.
# Without one its generate step stops with "requires target cece_nuopc_cap
# that is not in any export set".
install(TARGETS cece_nuopc_cap EXPORT cece-nuopc-cap ARCHIVE DESTINATION lib)
install(EXPORT cece-nuopc-cap DESTINATION lib/cmake/cece)

# Include the standalone mock testing harness
add_subdirectory(standalone)
