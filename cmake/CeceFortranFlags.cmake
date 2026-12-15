# Fortran flags that CECE's own sources need, by compiler. Included after
# Fortran is enabled and before the first target, from CECE's directory scope:
# a host model that adds CECE as a subdirectory keeps its own flags, and these
# are added to them for CECE's targets only.
#
# GNU Fortran ends a free-form line at 132 columns, counted after the
# preprocessor has run, and __FILE__ becomes the absolute path of the source.
# The NUOPC cap passes file=__FILE__ to ESMF's error checks, so without this
# flag it compiles in a checkout with a short path and stops with "Line
# truncated" in one with a long path.
if(CMAKE_Fortran_COMPILER_ID STREQUAL "GNU")
  set(CMAKE_Fortran_FLAGS "${CMAKE_Fortran_FLAGS} -ffree-line-length-none")
endif()
