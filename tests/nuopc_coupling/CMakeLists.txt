# -----------------------------------------------------------------------
# NUOPC field-coupling integration harness (spec 003).
# -----------------------------------------------------------------------
# Two-component driver app: the production CECE cap plus a minimal sink peer
# connected through a NUOPC Connector. Built only when ESMF and Fortran are
# available (the parent gate in src/driver/nuopc/CMakeLists.txt).

set(CMAKE_Fortran_MODULE_DIRECTORY ${CMAKE_BINARY_DIR}/modules)

add_executable(
  cece_nuopc_coupling_test
  cece_sink_mod.F90
  cece_met_source_mod.F90
  test_coupling_app.F90
)

set_target_properties(cece_nuopc_coupling_test PROPERTIES LINKER_LANGUAGE Fortran)

target_include_directories(
  cece_nuopc_coupling_test
  PRIVATE ${ESMF_INCLUDE_DIRS} ${CMAKE_Fortran_MODULE_DIRECTORY}
)

# cece_nuopc_cap carries the production cap and links the cece libraries
# (which export the path-based nuopc config queries the app uses for sink
# setup) and ESMF transitively. The explicit cece/ESMF entries mirror the
# standalone cap app's link line: the Fortran linker needs MPI on the command
# line in the same order to resolve libmpi symbols.
target_link_libraries(
  cece_nuopc_coupling_test
  PRIVATE cece_nuopc_cap cece ESMF::ESMF ${ESMF_LIBRARIES}
)

if(TARGET MPI::MPI_Fortran)
  target_link_libraries(cece_nuopc_coupling_test PRIVATE MPI::MPI_Fortran)
endif()

# -----------------------------------------------------------------------
# Corner ring of the host-block path (issue 163): on a six-tile parent grid
# the cap closes every DE's (nx+1) x (ny+1) corner ring with an ESMF halo of
# the CORNER-stagger coordinates, and a failure of the extraction is a failure
# on every PET. Needs ESMF only (an analytic cubed sphere), no data file.
# -----------------------------------------------------------------------
add_executable(test_cap_corner_ring test_cap_corner_ring.F90)
set_target_properties(test_cap_corner_ring PROPERTIES LINKER_LANGUAGE Fortran)
target_include_directories(
  test_cap_corner_ring
  PRIVATE ${ESMF_INCLUDE_DIRS} ${CMAKE_Fortran_MODULE_DIRECTORY}
)
target_link_libraries(test_cap_corner_ring PRIVATE cece_nuopc_cap cece ESMF::ESMF ${ESMF_LIBRARIES})
if(TARGET MPI::MPI_Fortran)
  target_link_libraries(test_cap_corner_ring PRIVATE MPI::MPI_Fortran)
endif()

set(
  _corner_ring_env
  "FI_PROVIDER=tcp;I_MPI_FABRICS=shm;OMPI_ALLOW_RUN_AS_ROOT=1;OMPI_ALLOW_RUN_AS_ROOT_CONFIRM=1"
)
set(_corner_ring_dir ${CMAKE_BINARY_DIR}/_corner_ring)

# 1 x 1, 1 x 2 and 2 x 2 DEs per tile: the ring is closed on every PET and the
# cells of all rings cover the sphere once. Each run dumps its rings.
foreach(_layout IN ITEMS "6;1;1" "12;1;2" "24;2;2")
  list(GET _layout 0 _np)
  list(GET _layout 1 _de_i)
  list(GET _layout 2 _de_j)
  file(MAKE_DIRECTORY ${_corner_ring_dir}/np${_np})
  add_test(
    NAME test_cap_corner_ring_np${_np}
    COMMAND
      ${MPIEXEC_EXECUTABLE} ${MPIEXEC_NUMPROC_FLAG} ${_np} ${MPIEXEC_PREFLAGS}
      $<TARGET_FILE:test_cap_corner_ring> --decomp ${_de_i} ${_de_j} --dump
      ${_corner_ring_dir}/np${_np}
    WORKING_DIRECTORY ${_corner_ring_dir}/np${_np}
  )
  set_tests_properties(
    test_cap_corner_ring_np${_np}
    PROPERTIES
      ENVIRONMENT "${_corner_ring_env}"
      FIXTURES_SETUP corner_ring_np${_np}
      PASS_REGULAR_EXPRESSION "corner_ring: PASS"
      TIMEOUT 300
      LABELS np${_np}
      PROCESSORS ${_np}
  )
endforeach()

# With one DE per tile every corner is owned; with several, part of each ring
# arrives through the halo. The same corner must carry the same bits.
foreach(_np IN ITEMS 12 24)
  add_test(
    NAME test_cap_corner_ring_np${_np}_equals_np6
    COMMAND
      ${MPIEXEC_EXECUTABLE} ${MPIEXEC_NUMPROC_FLAG} 1 ${MPIEXEC_PREFLAGS}
      $<TARGET_FILE:test_cap_corner_ring> --compare ${_corner_ring_dir}/np6
      ${_corner_ring_dir}/np${_np}
    WORKING_DIRECTORY ${_corner_ring_dir}
  )
  set_tests_properties(
    test_cap_corner_ring_np${_np}_equals_np6
    PROPERTIES
      ENVIRONMENT "${_corner_ring_env}"
      FIXTURES_REQUIRED "corner_ring_np6;corner_ring_np${_np}"
      PASS_REGULAR_EXPRESSION "corner_ring: PASS"
      TIMEOUT 120
      LABELS np1
      PROCESSORS 1
  )
endforeach()

# The failure case: 12 ranks on six DEs leave six PETs without a DE, which the
# host-block path refuses. The refusal is local to those PETs; all twelve must
# return it, or the six that hold a DE go on into the core's collective calls.
file(MAKE_DIRECTORY ${_corner_ring_dir}/partial)
add_test(
  NAME test_cap_corner_ring_failure_is_collective
  COMMAND
    ${MPIEXEC_EXECUTABLE} ${MPIEXEC_NUMPROC_FLAG} 12 ${MPIEXEC_PREFLAGS}
    $<TARGET_FILE:test_cap_corner_ring> --decomp 1 1
  WORKING_DIRECTORY ${_corner_ring_dir}/partial
)
set_tests_properties(
  test_cap_corner_ring_failure_is_collective
  PROPERTIES
    ENVIRONMENT "${_corner_ring_env}"
    PASS_REGULAR_EXPRESSION "all 12 PETs stopped together"
    FAIL_REGULAR_EXPRESSION "not collective"
    TIMEOUT 120
    LABELS np12
    PROCESSORS 12
)

# The check behind the "open corner ring" error, on a hand-made ring.
add_test(
  NAME test_cap_corner_ring_open_count
  COMMAND
    ${MPIEXEC_EXECUTABLE} ${MPIEXEC_NUMPROC_FLAG} 1 ${MPIEXEC_PREFLAGS}
    $<TARGET_FILE:test_cap_corner_ring> --unit
  WORKING_DIRECTORY ${_corner_ring_dir}
)
set_tests_properties(
  test_cap_corner_ring_open_count
  PROPERTIES
    ENVIRONMENT "${_corner_ring_env}"
    PASS_REGULAR_EXPRESSION "corner_ring: PASS"
    TIMEOUT 120
    LABELS np1
    PROCESSORS 1
)

# -----------------------------------------------------------------------
# Integration test: sink-received exports == standalone output (np1/np2),
# unconnected exports pruned at realization, and the host-designated geometry
# cases (CECE_SetHostGeometry: uniform host grid at np1/np2, a six-tile cubed
# sphere at np6, np12 and np24 launched oversubscribed with the exports compared
# point by point, and two negative cases). Gated on the
# CEDS fixture like the driver parity tests.
# -----------------------------------------------------------------------
if(EXISTS "${PROJECT_SOURCE_DIR}/data/OC-em-anthro_CMIP_CEDS_2023.nc")
  add_test(
    NAME test_nuopc_field_coupling
    COMMAND
      ${CMAKE_COMMAND} -E env "MPIEXEC_EXECUTABLE=${MPIEXEC_EXECUTABLE}"
      "MPIEXEC_NUMPROC_FLAG=${MPIEXEC_NUMPROC_FLAG}" bash
      ${CMAKE_CURRENT_SOURCE_DIR}/test_nuopc_field_coupling.sh --app
      $<TARGET_FILE:cece_nuopc_coupling_test> --nuopc-app $<TARGET_FILE:cece_nuopc_app> --cxx-driver
      $<TARGET_FILE:cece_standalone_driver> --config
      ${PROJECT_SOURCE_DIR}/examples/cece_config_ceds_oc_small_coupled.yaml --dictionary
      ${CMAKE_CURRENT_SOURCE_DIR}/test_field_dictionary.yaml --comparator $<TARGET_FILE:nccmp_var>
      --block-compare $<TARGET_FILE:test_cap_corner_ring> --var oc --workdir
      ${CMAKE_BINARY_DIR}/_coupling_workdir
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
  )
  set_tests_properties(
    test_nuopc_field_coupling
    PROPERTIES
      DEPENDS
        "cece_nuopc_coupling_test;cece_nuopc_app;cece_standalone_driver;nccmp_var;test_cap_corner_ring"
      ENVIRONMENT
        "FI_PROVIDER=tcp;I_MPI_FABRICS=shm;OMPI_ALLOW_RUN_AS_ROOT=1;OMPI_ALLOW_RUN_AS_ROOT_CONFIRM=1"
      TIMEOUT 900
      LABELS np2
      PROCESSORS 2
  )
endif()
