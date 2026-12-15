# A stand-in for CECE's top CMakeLists.txt: it includes the file that decides
# what kind of library cece_core and cece_driver are, from its own directory
# scope as CECE does, and prints what was decided. Configured by itself it is
# the top-level project; through ../CMakeLists.txt it is a component of a host.
cmake_minimum_required(VERSION 3.20)
project(cece_library_type_component LANGUAGES NONE)

include("${CECE_TEST_LIBRARY_TYPE_FILE}")
message(STATUS "decided: kind=${CECE_LIBRARY_KIND} top_level=${CECE_TOP_LEVEL}")
