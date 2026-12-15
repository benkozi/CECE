# What kind of library cece_core and cece_driver are. Included from CECE's top
# CMakeLists.txt before either is declared; it sets
#
#   CECE_TOP_LEVEL     ON when CECE is the project being built, OFF when a host
#                      model added it with add_subdirectory
#   CECE_LIBRARY_KIND  SHARED or STATIC, for the two add_library calls
#
# Built alone, CECE's libraries are shared, as they have always been: its
# tests, its Python bindings and its installed tree load them.
#
# As a component of a host they are what the host builds: static, unless the
# host turns BUILD_SHARED_LIBS on. A host such as the UFS weather model links
# static components into one executable with its Fortran driver, and finds
# ESMF as a static library with ESMF's own FindESMF.cmake. That module puts
# esmf.mk's Fortran link line on the ESMF::ESMF target. A shared cece_core is
# linked by the C++ driver, which rejects the Fortran driver's options on that
# line (with the Intel compilers "-threads" and "-cxxlib": icpx stops with
# "unknown argument"). A static cece_core has no link step: the line is used
# once, by the host, with the driver it is for.
#
# CECE_LIBRARY_TYPE=SHARED or STATIC overrides the choice either way.
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  set(CECE_TOP_LEVEL ON)
else()
  set(CECE_TOP_LEVEL OFF)
endif()

set(
  CECE_LIBRARY_TYPE
  "AUTO"
  CACHE STRING
  "Kind of cece_core and cece_driver: AUTO (shared alone, the host's kind as a component), SHARED or STATIC"
)
set_property(CACHE CECE_LIBRARY_TYPE PROPERTY STRINGS AUTO SHARED STATIC)

if(CECE_LIBRARY_TYPE STREQUAL "SHARED" OR CECE_LIBRARY_TYPE STREQUAL "STATIC")
  set(CECE_LIBRARY_KIND "${CECE_LIBRARY_TYPE}")
  set(_cece_library_reason "CECE_LIBRARY_TYPE")
elseif(NOT CECE_LIBRARY_TYPE STREQUAL "AUTO")
  message(
    FATAL_ERROR
    "CECE_LIBRARY_TYPE is '${CECE_LIBRARY_TYPE}': it must be AUTO, SHARED or STATIC."
  )
elseif(CECE_TOP_LEVEL)
  set(CECE_LIBRARY_KIND "SHARED")
  set(_cece_library_reason "CECE is the top-level project")
elseif(BUILD_SHARED_LIBS)
  set(CECE_LIBRARY_KIND "SHARED")
  set(_cece_library_reason "a component of ${CMAKE_PROJECT_NAME}, which builds shared libraries")
else()
  set(CECE_LIBRARY_KIND "STATIC")
  set(_cece_library_reason "a component of ${CMAKE_PROJECT_NAME}, which builds static libraries")
endif()

message(STATUS "CECE libraries: ${CECE_LIBRARY_KIND} (${_cece_library_reason})")
unset(_cece_library_reason)
