# A stand-in for one Fortran source of CECE that passes __FILE__ to a call, as
# the NUOPC cap passes it to ESMF's error checks. Built by tests/test_scripts.py
# from a copy in a directory with a long path, with GNU Fortran.
#
#   CECE_TEST_FLAGS_FILE  cmake/CeceFortranFlags.cmake, to include it as CECE's
#                         CMakeLists.txt does; empty to build without it
cmake_minimum_required(VERSION 3.20)
project(cece_gnu_fortran_line_length LANGUAGES Fortran)

if(CECE_TEST_FLAGS_FILE)
  include("${CECE_TEST_FLAGS_FILE}")
endif()

add_library(file_macro OBJECT file_macro.F90)
